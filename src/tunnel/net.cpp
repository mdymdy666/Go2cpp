/**
 * @file net.cpp
 * @brief 隧道模块的 TCP 层与 `relay::Stream` 适配实现。
 *
 * @details 关键取舍：
 *
 * 1. **非阻塞 fd + 显式 `poll`**：不依赖任何运行时调度器，超时可精确控制，
 *    `shutdown(2)` 能立即唤醒等待者。
 * 2. **`Shutdown()` 不关 fd**：fd 只在析构时 `close`，杜绝「读线程仍握着旧 fd、
 *    新连接复用了同一 fd」的 ABA 竞态。代价是调用方必须保证析构发生在所有
 *    使用线程退出之后——RelayPipe::Run 返回即满足。
 * 3. **超时不算错误**：`SocketStream::Read` 内部把 `ETIMEDOUT` 当作「暂无数据」
 *    继续等待，避免 HTTP keep-alive 的空闲期被 RelayPipe 的写 deadline 误判。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#if defined(_WIN32)
#include "tls_schannel.hpp"  // Schannel 后端；必须先于任何 Windows 头（_WIN32_WINNT）
#endif

#include "go2cpp/tunnel/net.hpp"

#include "go2cpp/platform/net_types.hpp"  // TCP_NODELAY / pollfd / iovec
#include "go2cpp/platform/socket_compat.hpp"  // 创建/关闭/等待/半关闭/选项
#include <cerrno>
#include <cstring>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// TLS 编译开关：由 cmake/Go2CppTunnel.cmake 以 1/0 注入。
// 未定义时按 0 处理，避免手工编译（如 MinGW -fsyntax-only 门禁）把 OpenSSL
// 头文件拉进来——那会在无 OpenSSL 的工具链上直接编译失败。
#ifndef GO2CPP_WITH_TLS
#define GO2CPP_WITH_TLS 0
#endif

#if !defined(_WIN32) && GO2CPP_WITH_TLS
// 隧道 control/data 连接的传输层加密：Linux/POSIX 用 OpenSSL 实现。
// TLS=OFF 时整个 OpenSSL 层不参与编译（见下方 #elif 的明文桩）。
// Windows 侧没有 OpenSSL 交叉工具链（见 docs/reports/t3/tunnel-tls.md），
// 本文件在 Windows 上保持明文并给出 Schannel/静态 OpenSSL 的移植方案。
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <csignal>
#endif

#include "go2cpp/concurrency/coroutine.hpp"  // 协程上下文：PollFd 走 WaitFd

#include "go2cpp/platform/socket_option.hpp"
#include "go2cpp/platform/last_error.hpp"  // WsaToErrno / LastSocketErrorCode
namespace go2cpp {
namespace tunnel {
namespace {

constexpr int kMaxDialAttempts = 4;

/// 把点分 IPv4 / IPv6 字面量解析进 `sockaddr_storage`；成功返回 family。
int ParseLiteral(const std::string& host, std::uint16_t port,
                 sockaddr_storage* storage, socklen_t* length) {
    sockaddr_in v4{};
    if (::inet_pton(AF_INET, host.c_str(), &v4.sin_addr) == 1) {
        v4.sin_family = AF_INET;
        v4.sin_port = htons(port);
        std::memcpy(storage, &v4, sizeof(v4));
        *length = sizeof(v4);
        return AF_INET;
    }
    sockaddr_in6 v6{};
    if (::inet_pton(AF_INET6, host.c_str(), &v6.sin6_addr) == 1) {
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(port);
        std::memcpy(storage, &v6, sizeof(v6));
        *length = sizeof(v6);
        return AF_INET6;
    }
    return AF_UNSPEC;
}

/// 解析 `host:port`；返回 0 表示成功。
int Resolve(const std::string& host, std::uint16_t port, bool passive,
            int sock_type, sockaddr_storage* storage, socklen_t* length,
            std::string* err) {
    const int literal = ParseLiteral(host, port, storage, length);
    if (literal != AF_UNSPEC) {
        return 0;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = sock_type;
    if (passive) {
        hints.ai_flags = AI_PASSIVE | AI_ADDRCONFIG;
    } else {
        hints.ai_flags = AI_ADDRCONFIG;
    }
    const std::string service = std::to_string(port);
    addrinfo* result = nullptr;
    const int rc = ::getaddrinfo(passive && host.empty() ? nullptr : host.c_str(),
                                 service.c_str(), &hints, &result);
    if (rc != 0) {
        if (err != nullptr) {
            *err = "resolve " + host + ": " + ::gai_strerror(rc);
        }
        return -1;
    }
    int status = -1;
    for (addrinfo* current = result; current != nullptr;
         current = current->ai_next) {
        if (current->ai_addrlen > sizeof(sockaddr_storage)) {
            continue;
        }
        std::memcpy(storage, current->ai_addr, current->ai_addrlen);
        *length = static_cast<socklen_t>(current->ai_addrlen);
        status = 0;
        break;
    }
    ::freeaddrinfo(result);
    if (status != 0 && err != nullptr) {
        *err = "resolve " + host + ": no usable address";
    }
    return status;
}

/// 设置非阻塞、CLOEXEC、TCP_NODELAY、SO_KEEPALIVE。
bool ConfigureFd(SocketHandle fd) {
    // 四项设置全部走 platform 封装：POSIX 侧是 fcntl，Windows 侧是
    // ioctlsocket / SetHandleInformation / 类型正确的 setsockopt。
    // 本模块在 Windows 上整体不参与构建（cmake/Go2CppTunnel.cmake），但同一份
    // 代码必须能被 Windows 目标解析（MinGW -fsyntax-only 门禁）。
    const SocketHandle handle = fd;
    if (!platform::SetNonBlockingSocket(handle)) {
        return false;
    }
    (void)platform::SetCloExecSocket(handle);
    (void)platform::SetSocketOptionInt(handle, IPPROTO_TCP, TCP_NODELAY, 1);
    (void)platform::SetSocketOptionInt(handle, SOL_SOCKET, SO_KEEPALIVE, 1);
    return true;
}

/// 地址转 `ip:port` 文本。
std::string FormatSockaddr(const sockaddr* address, socklen_t length) {
    if (address == nullptr) {
        return {};
    }
    char host[INET6_ADDRSTRLEN] = {};
    std::uint16_t port = 0;
    if (address->sa_family == AF_INET && length >= sizeof(sockaddr_in)) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        ::inet_ntop(AF_INET, &v4->sin_addr, host, sizeof(host));
        port = ntohs(v4->sin_port);
    } else if (address->sa_family == AF_INET6 &&
               length >= sizeof(sockaddr_in6)) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
        ::inet_ntop(AF_INET6, &v6->sin6_addr, host, sizeof(host));
        port = ntohs(v6->sin6_port);
    } else {
        return {};
    }
    return std::string(host) + ":" + std::to_string(port);
}

/// @brief 读最近一次 socket 错误并**归一为 errno 值**（跨平台）。
///
/// @details Windows 的 `WSAGetLastError()`（`WSAEWOULDBLOCK=10035` 等）与
///          `errno`（`EAGAIN=11`）是两个域，直接比较永远不等；而 `strerror(errno)`
///          在 socket 失败后只会打印 "No error"。所以本模块所有错误判据都先过
///          这个函数（内部走 `platform::WsaToErrno` 的同一张映射表）。
/// @return 与 POSIX 同义的 errno 值；Linux 上就是 `errno`。
int SockErrno() noexcept {
    // platform 已收口两平台差异：POSIX 原样返回 errno，Windows 把
    // `WSAGetLastError()` 的两个错误域归一成 POSIX errno。
    return platform::WsaToErrno(platform::LastSocketErrorCode());
}

/// @brief 错误码 → 人类可读文本。
/// @param code [in] 已归一的 errno 值（`SockErrno()` 或 `ETIMEDOUT` 等内部码）。
/// @return 两平台都可读的错误串；Windows 上不会再出现「No error」。
std::string SockErrText(int code) {
#if defined(_WIN32)
    // Windows 的 socket 错误经 WsaToErrno 归一后是 MSVC errno 值
    // （ECONNREFUSED=107 等），msvcrt/UCRT 的 strerror 只覆盖 0..43，对这些
    // 值统一返回 "Unknown error"。这里给 POSIX 语义的稳定文本，覆盖本模块
    // 会遇到的错误码；未命中时保留 strerror，并把 "Unknown error" 改写为
    // "socket error <code>"，不把未知错误伪装成普通 errno 文本。
    switch (code) {
        case 0: return "No error";
        case EAGAIN: return "Resource temporarily unavailable";
        case EINTR: return "Interrupted system call";
        case EINPROGRESS: return "Operation now in progress";
        case EALREADY: return "Operation already in progress";
        case ECONNRESET: return "Connection reset by peer";
        case ECONNABORTED: return "Software caused connection abort";
        case ECONNREFUSED: return "Connection refused";
        case ETIMEDOUT: return "Connection timed out";
        case EPIPE: return "Broken pipe";
        case ENOTCONN: return "Socket is not connected";
        case EBADF: return "Bad file descriptor";
        case EINVAL: return "Invalid argument";
        case EMSGSIZE: return "Message too long";
        case EAFNOSUPPORT: return "Address family not supported";
        case ENOBUFS: return "No buffer space available";
        case EADDRINUSE: return "Address already in use";
        case EADDRNOTAVAIL: return "Cannot assign requested address";
        case ENETUNREACH: return "Network is unreachable";
        case EHOSTUNREACH: return "No route to host";
        case EACCES: return "Permission denied";
        case EOPNOTSUPP: return "Operation not supported";
        case EFAULT: return "Bad address";
        case EMFILE: return "Too many open files";
        case EIO: return "Input/output error";
        case ECANCELED: return "Operation canceled";
        default: break;
    }
    std::string text = std::strerror(code);
    if (text.empty() || text == "Unknown error") {
        return "socket error " + std::to_string(code);
    }
    return text;
#else
    // POSIX 的 strerror 对未收录的 errno 返回 "Unknown error"（部分实现带码），
    // 与 Windows 分支统一成可诊断的 "socket error <code>"，避免不可排查的文本。
    std::string text = std::strerror(code);
    if (text.empty() || text.rfind("Unknown error", 0) == 0) {
        return "socket error " + std::to_string(code);
    }
    return text;
#endif
}


#if !defined(_WIN32) && GO2CPP_WITH_TLS
// ============================================================================
// TLS 传输层（OpenSSL）
// ============================================================================
//
// 定位：tunnel 的 control/data 连接都经由 `TcpConn::Dial` /
// `TcpListener::Accept` 建立。TLS 做成**连接级透明层**：握手完成后
// Read/Write/Shutdown 自动走 SSL_*，mux/protocol/relay 代码零改动。
//
// 配置（环境变量；tunnel 的 CLI parser 不在本次改动范围，等价映射见报告）：
//   服务端：GO2CPP_TUNNEL_TLS=1
//           GO2CPP_TUNNEL_TLS_CERT=<PEM 证书链>
//           GO2CPP_TUNNEL_TLS_KEY=<PEM 私钥>
//           GO2CPP_TUNNEL_TLS_PORTS=<要求 TLS 的监听端口，逗号分隔；缺省全部>
//           GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS=<默认 5000>
//   客户端：GO2CPP_TUNNEL_TLS=1
//           GO2CPP_TUNNEL_TLS_SERVER=<host:port；仅该目标 TLS，缺省 fail-closed>
//           GO2CPP_TUNNEL_TLS_CA=<CA PEM；缺省系统信任库>
//           GO2CPP_TUNNEL_TLS_INSECURE=1（跳过校验，仅测试）
//           GO2CPP_TUNNEL_TLS_SERVER_NAME=<SNI/校验名；缺省 host>
//
// 线程模型：OpenSSL 的 SSL 对象不是线程安全的，而 mux 的接收线程与发送线程
// 会并发读写同一条 control 连接。每次 SSL_* 调用都在 `TlsSession::io` 内完成，
// 遇到 WANT_READ/WANT_WRITE 时释放锁再等待——因此读阻塞不会挡住写线程。
// 协程模式：等待经 `TcpConn::PollFd` 的 `WaitFd()` 分支让出 worker；SSL_*
// 与 SSL_get_error 始终在同一把锁内成对出现，持锁不跨等待。

/// 一条连接上的 TLS 会话；fd → 会话由 `TlsRegistry()` 维护。
struct TlsSession {
    SSL* ssl = nullptr;
    std::mutex io;                 ///< 串行化 SSL_*（读/写线程共享）
    std::atomic<bool> eof{false};  ///< 对端 close_notify 或连接已断
    std::atomic<bool> shutdown_sent{false};

    ~TlsSession() {
        if (ssl != nullptr) {
            SSL_free(ssl);
            ssl = nullptr;
        }
    }
};

std::mutex& TlsRegistryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<SocketHandle, std::shared_ptr<TlsSession>>& TlsRegistry() {
    static std::unordered_map<SocketHandle, std::shared_ptr<TlsSession>> registry;
    return registry;
}

std::shared_ptr<TlsSession> FindTlsSession(SocketHandle fd) {
    std::lock_guard<std::mutex> lock(TlsRegistryMutex());
    auto& registry = TlsRegistry();
    const auto it = registry.find(fd);
    return it == registry.end() ? nullptr : it->second;
}

void RegisterTlsSession(SocketHandle fd, std::shared_ptr<TlsSession> session) {
    std::lock_guard<std::mutex> lock(TlsRegistryMutex());
    TlsRegistry()[fd] = std::move(session);
}

void UnregisterTlsSession(SocketHandle fd) {
    std::shared_ptr<TlsSession> released;
    {
        std::lock_guard<std::mutex> lock(TlsRegistryMutex());
        auto& registry = TlsRegistry();
        const auto it = registry.find(fd);
        if (it == registry.end()) {
            return;
        }
        released = std::move(it->second);
        registry.erase(it);
    }
    // SSL_free 在锁外执行（可能触发 BIO 析构等内部锁）。
}

std::string TlsEnv(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

bool TlsEnvFlag(const char* name) {
    std::string value = TlsEnv(name);
    if (value.empty()) {
        return false;
    }
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value == "1" || value == "true" || value == "on" || value == "yes";
}

int TlsEnvInt(const char* name, int fallback) {
    const std::string text = TlsEnv(name);
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || parsed <= 0 || parsed > 600000) {
        return fallback;
    }
    return static_cast<int>(parsed);
}

/// 取空 OpenSSL 错误队列，拼成一行诊断文本。
std::string TlsErrorQueue() {
    std::string out;
    char buffer[256] = {};
    unsigned long code = 0;
    while ((code = ERR_get_error()) != 0) {
        ERR_error_string_n(code, buffer, sizeof(buffer));
        if (!out.empty()) {
            out += "; ";
        }
        out += buffer;
    }
    return out;
}

/// 进程级一次性初始化：忽略 SIGPIPE 并初始化 OpenSSL。
/// @note OpenSSL 的 socket BIO 用 write(2)；对端先关闭时默认动作会杀进程。
///       tunnel-server/client 是独立守护进程，忽略 SIGPIPE 是常规做法，
///       所有写失败统一转成 EPIPE / SSL_ERROR_SYSCALL 由上层收尾。
void TlsInitOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::signal(SIGPIPE, SIG_IGN);
        (void)OPENSSL_init_ssl(
            OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS,
            nullptr);
    });
}

/// 服务端 TLS 配置（进程级缓存；改 env 需重启进程）。
struct TlsServerConfig {
    bool enabled = false;
    std::string cert;
    std::string key;
    std::vector<std::uint16_t> ports;  ///< 空 = 所有监听端口都要求 TLS
    int handshake_timeout_ms = 5000;
};

const TlsServerConfig& ServerTlsConfig() {
    static const TlsServerConfig config = [] {
        TlsServerConfig cfg;
        cfg.enabled = TlsEnvFlag("GO2CPP_TUNNEL_TLS");
        cfg.cert = TlsEnv("GO2CPP_TUNNEL_TLS_CERT");
        cfg.key = TlsEnv("GO2CPP_TUNNEL_TLS_KEY");
        cfg.handshake_timeout_ms =
            TlsEnvInt("GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS", 5000);
        const std::string ports = TlsEnv("GO2CPP_TUNNEL_TLS_PORTS");
        std::size_t start = 0;
        while (!ports.empty() && start < ports.size()) {
            const std::size_t comma = ports.find(',', start);
            const std::string piece = ports.substr(
                start, comma == std::string::npos ? std::string::npos
                                                  : comma - start);
            if (!piece.empty()) {
                const long port = std::strtol(piece.c_str(), nullptr, 10);
                if (port > 0 && port <= 65535) {
                    cfg.ports.push_back(static_cast<std::uint16_t>(port));
                }
            }
            if (comma == std::string::npos) {
                break;
            }
            start = comma + 1;
        }
        if (cfg.enabled && (cfg.cert.empty() || cfg.key.empty())) {
            std::fprintf(stderr,
                         "tunnel TLS: GO2CPP_TUNNEL_TLS=1 但缺少 "
                         "GO2CPP_TUNNEL_TLS_CERT/GO2CPP_TUNNEL_TLS_KEY，"
                         "TLS 监听将拒绝连接（fail-closed）\n");
        }
        return cfg;
    }();
    return config;
}

/// 该监听端口是否要求 TLS。开关打开且未指定 PORTS 时全部要求（安全默认）。
bool ServerTlsForPort(std::uint16_t port) {
    const TlsServerConfig& config = ServerTlsConfig();
    if (!config.enabled) {
        return false;
    }
    if (config.ports.empty()) {
        return true;
    }
    return std::find(config.ports.begin(), config.ports.end(), port) !=
           config.ports.end();
}

/// 客户端 TLS 配置。
struct TlsClientConfig {
    bool enabled = false;
    std::string server;  ///< host:port；只对匹配目标的 Dial 启用 TLS
    std::string ca;
    std::string server_name;
    bool insecure = false;
    int handshake_timeout_ms = 5000;
};

const TlsClientConfig& ClientTlsConfig() {
    static const TlsClientConfig config = [] {
        TlsClientConfig cfg;
        cfg.enabled = TlsEnvFlag("GO2CPP_TUNNEL_TLS");
        cfg.server = TlsEnv("GO2CPP_TUNNEL_TLS_SERVER");
        cfg.ca = TlsEnv("GO2CPP_TUNNEL_TLS_CA");
        cfg.server_name = TlsEnv("GO2CPP_TUNNEL_TLS_SERVER_NAME");
        cfg.insecure = TlsEnvFlag("GO2CPP_TUNNEL_TLS_INSECURE");
        cfg.handshake_timeout_ms =
            TlsEnvInt("GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS", 5000);
        if (cfg.enabled && cfg.server.empty()) {
            std::fprintf(stderr,
                         "tunnel TLS: GO2CPP_TUNNEL_TLS=1 但缺少 "
                         "GO2CPP_TUNNEL_TLS_SERVER，Dial 将拒绝明文回退\n");
        }
        return cfg;
    }();
    return config;
}

/// 服务端 SSL_CTX（进程级缓存；加载失败后不再重试，避免每条连接刷错误）。
std::shared_ptr<SSL_CTX> ServerTlsContext(std::string* err) {
    static std::mutex mutex;
    static std::shared_ptr<SSL_CTX> context;
    static std::string failure;
    std::lock_guard<std::mutex> lock(mutex);
    if (context) {
        return context;
    }
    if (!failure.empty()) {
        if (err != nullptr) {
            *err = failure;
        }
        return nullptr;
    }
    const TlsServerConfig& config = ServerTlsConfig();
    SSL_CTX* created = SSL_CTX_new(TLS_server_method());
    std::string detail;
    if (created == nullptr) {
        detail = "SSL_CTX_new: " + TlsErrorQueue();
    } else {
        (void)SSL_CTX_set_min_proto_version(created, TLS1_2_VERSION);
        SSL_CTX_set_options(created, SSL_OP_NO_COMPRESSION);
        SSL_CTX_set_mode(created, SSL_MODE_ENABLE_PARTIAL_WRITE |
                                      SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        if (config.cert.empty() || config.key.empty()) {
            detail = "GO2CPP_TUNNEL_TLS_CERT / GO2CPP_TUNNEL_TLS_KEY 未设置";
        } else if (SSL_CTX_use_certificate_chain_file(
                       created, config.cert.c_str()) != 1) {
            detail = "加载证书失败(" + config.cert + "): " + TlsErrorQueue();
        } else if (SSL_CTX_use_PrivateKey_file(created, config.key.c_str(),
                                               SSL_FILETYPE_PEM) != 1) {
            detail = "加载私钥失败(" + config.key + "): " + TlsErrorQueue();
        } else if (SSL_CTX_check_private_key(created) != 1) {
            detail = "证书与私钥不匹配: " + TlsErrorQueue();
        }
        if (!detail.empty()) {
            SSL_CTX_free(created);
            created = nullptr;
        }
    }
    if (created == nullptr) {
        failure = "tunnel TLS 服务端配置错误: " + detail;
        std::fprintf(stderr, "%s\n", failure.c_str());
        if (err != nullptr) {
            *err = failure;
        }
        return nullptr;
    }
    context = std::shared_ptr<SSL_CTX>(
        created, [](SSL_CTX* ctx) { SSL_CTX_free(ctx); });
    return context;
}

/// 客户端 SSL_CTX（进程级缓存）。
std::shared_ptr<SSL_CTX> ClientTlsContext(std::string* err) {
    static std::mutex mutex;
    static std::shared_ptr<SSL_CTX> context;
    static std::string failure;
    std::lock_guard<std::mutex> lock(mutex);
    if (context) {
        return context;
    }
    if (!failure.empty()) {
        if (err != nullptr) {
            *err = failure;
        }
        return nullptr;
    }
    const TlsClientConfig& config = ClientTlsConfig();
    SSL_CTX* created = SSL_CTX_new(TLS_client_method());
    std::string detail;
    if (created == nullptr) {
        detail = "SSL_CTX_new: " + TlsErrorQueue();
    } else {
        (void)SSL_CTX_set_min_proto_version(created, TLS1_2_VERSION);
        SSL_CTX_set_options(created, SSL_OP_NO_COMPRESSION);
        SSL_CTX_set_mode(created, SSL_MODE_ENABLE_PARTIAL_WRITE |
                                      SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        if (config.insecure) {
            // 测试便利：不校验链与主机名。生产必须用 CA 校验（默认路径）。
            SSL_CTX_set_verify(created, SSL_VERIFY_NONE, nullptr);
        } else {
            SSL_CTX_set_verify(created, SSL_VERIFY_PEER, nullptr);
            int loaded = 0;
            if (!config.ca.empty()) {
                loaded = SSL_CTX_load_verify_locations(created, config.ca.c_str(),
                                                       nullptr);
            } else {
                loaded = SSL_CTX_set_default_verify_paths(created);
            }
            if (loaded != 1) {
                detail = "加载 CA 失败: " + TlsErrorQueue();
            }
        }
        if (!detail.empty()) {
            SSL_CTX_free(created);
            created = nullptr;
        }
    }
    if (created == nullptr) {
        failure = "tunnel TLS 客户端配置错误: " + detail;
        std::fprintf(stderr, "%s\n", failure.c_str());
        if (err != nullptr) {
            *err = failure;
        }
        return nullptr;
    }
    context = std::shared_ptr<SSL_CTX>(
        created, [](SSL_CTX* ctx) { SSL_CTX_free(ctx); });
    return context;
}

/// 设置证书主机名校验（IP 字面量走 set1_ip_asc，DNS 走 SSL_set1_host）。
bool TlsConfigurePeerName(SSL* ssl, const std::string& name) {
    if (name.empty()) {
        return true;
    }
    unsigned char address[sizeof(struct in6_addr)] = {};
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    const bool is_ip = ::inet_pton(AF_INET, name.c_str(), address) == 1 ||
                       ::inet_pton(AF_INET6, name.c_str(), address) == 1;
    const int ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(param, name.c_str())
                         : SSL_set1_host(ssl, name.c_str());
    return ok == 1;
}

/// 非阻塞握手循环：WANT_READ/WANT_WRITE 时按剩余预算 poll。
bool TlsHandshake(SSL* ssl, SocketHandle fd, bool server, int timeout_ms,
                  std::string* err) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeout_ms));
    for (;;) {
        ERR_clear_error();
        const int rc = server ? SSL_accept(ssl) : SSL_connect(ssl);
        if (rc == 1) {
            return true;
        }
        const int ssl_error = SSL_get_error(ssl, rc);
        short events = 0;
        if (ssl_error == SSL_ERROR_WANT_READ) {
            events = POLLIN;
        } else if (ssl_error == SSL_ERROR_WANT_WRITE) {
            events = POLLOUT;
        } else {
            std::string detail = TlsErrorQueue();
            if (err != nullptr) {
                *err = server ? "TLS 服务端握手失败" : "TLS 客户端握手失败";
                if (!detail.empty()) {
                    *err += ": " + detail;
                }
            }
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (err != nullptr) {
                *err = "TLS 握手超时";
            }
            return false;
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count());
        const int poll_error = TcpConn::PollFd(fd, events, std::max(1, wait_ms));
        if (poll_error != 0) {
            if (err != nullptr) {
                *err = "TLS 握手等待失败: " + SockErrText(poll_error);
            }
            return false;
        }
    }
}

/// 客户端握手并登记会话；成功返回会话，失败返回 nullptr。
std::shared_ptr<TlsSession> TlsClientHandshake(SocketHandle fd,
                                               const std::string& host,
                                               std::string* err) {
    TlsInitOnce();
    std::shared_ptr<SSL_CTX> context = ClientTlsContext(err);
    if (!context) {
        return nullptr;
    }
    SSL* ssl = SSL_new(context.get());
    if (ssl == nullptr) {
        if (err != nullptr) {
            *err = "SSL_new: " + TlsErrorQueue();
        }
        return nullptr;
    }
    if (SSL_set_fd(ssl, static_cast<int>(ToNative(fd))) != 1) {
        if (err != nullptr) {
            *err = "SSL_set_fd: " + TlsErrorQueue();
        }
        SSL_free(ssl);
        return nullptr;
    }
    const TlsClientConfig& config = ClientTlsConfig();
    const std::string name =
        config.server_name.empty() ? host : config.server_name;
    if (!name.empty() &&
        SSL_set_tlsext_host_name(ssl, name.c_str()) != 1) {
        if (err != nullptr) {
            *err = "设置 SNI 失败: " + TlsErrorQueue();
        }
        SSL_free(ssl);
        return nullptr;
    }
    if (!config.insecure && !name.empty() &&
        !TlsConfigurePeerName(ssl, name)) {
        if (err != nullptr) {
            *err = "设置证书校验主机名失败";
        }
        SSL_free(ssl);
        return nullptr;
    }
    if (!TlsHandshake(ssl, fd, false, config.handshake_timeout_ms, err)) {
        SSL_free(ssl);
        return nullptr;
    }
    auto session = std::make_shared<TlsSession>();
    session->ssl = ssl;
    RegisterTlsSession(fd, session);
    return session;
}

/// 服务端握手并登记会话；成功返回会话，失败返回 nullptr。
std::shared_ptr<TlsSession> TlsServerHandshake(SocketHandle fd,
                                               std::string* err) {
    TlsInitOnce();
    std::shared_ptr<SSL_CTX> context = ServerTlsContext(err);
    if (!context) {
        return nullptr;
    }
    SSL* ssl = SSL_new(context.get());
    if (ssl == nullptr) {
        if (err != nullptr) {
            *err = "SSL_new: " + TlsErrorQueue();
        }
        return nullptr;
    }
    if (SSL_set_fd(ssl, static_cast<int>(ToNative(fd))) != 1) {
        if (err != nullptr) {
            *err = "SSL_set_fd: " + TlsErrorQueue();
        }
        SSL_free(ssl);
        return nullptr;
    }
    if (!TlsHandshake(ssl, fd, true, ServerTlsConfig().handshake_timeout_ms,
                      err)) {
        SSL_free(ssl);
        return nullptr;
    }
    auto session = std::make_shared<TlsSession>();
    session->ssl = ssl;
    RegisterTlsSession(fd, session);
    return session;
}

/// TLS 读：错误分类与 `TcpConn::Read` 一致（ETIMEDOUT / ECANCELED / eof）。
IoResult TlsReadImpl(TlsSession& session, const std::atomic<bool>& closed,
                     SocketHandle fd, void* data, std::size_t length,
                     int timeout_ms) {
    IoResult result;
    auto* bytes = static_cast<std::uint8_t*>(data);
    const auto deadline =
        timeout_ms < 0
            ? std::chrono::steady_clock::time_point::max()
            : std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(timeout_ms);
    const int request = length > static_cast<std::size_t>(INT_MAX)
                            ? INT_MAX
                            : static_cast<int>(length);
    for (;;) {
        if (closed.load(std::memory_order_acquire)) {
            result.error = ECANCELED;
            return result;
        }
        int received = 0;
        int ssl_error = SSL_ERROR_NONE;
        {
            std::lock_guard<std::mutex> lock(session.io);
            if (session.eof.load(std::memory_order_acquire)) {
                result.eof = true;
                return result;
            }
            ERR_clear_error();
            received = SSL_read(session.ssl, bytes, request);
            if (received <= 0) {
                ssl_error = SSL_get_error(session.ssl, received);
            }
        }
        if (received > 0) {
            result.count = static_cast<std::size_t>(received);
            return result;
        }
        if (ssl_error == SSL_ERROR_WANT_READ ||
            ssl_error == SSL_ERROR_WANT_WRITE) {
            const short events =
                ssl_error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT;
            int wait_ms = -1;
            if (timeout_ms >= 0) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    result.error = ETIMEDOUT;
                    return result;
                }
                wait_ms = static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - now)
                        .count());
                if (wait_ms <= 0) {
                    result.error = ETIMEDOUT;
                    return result;
                }
            }
            const int poll_error = TcpConn::PollFd(fd, events, wait_ms);
            if (poll_error == ETIMEDOUT) {
                result.error = ETIMEDOUT;
                return result;
            }
            if (poll_error != 0) {
                result.error = poll_error;
                return result;
            }
            continue;
        }
        if (ssl_error == SSL_ERROR_ZERO_RETURN) {
            session.eof.store(true, std::memory_order_release);
            result.eof = true;
            return result;
        }
        if (ssl_error == SSL_ERROR_SYSCALL && ERR_peek_error() == 0) {
            // 对端直接关 TCP（没有 close_notify）：与明文 Read 的 eof 语义一致。
            session.eof.store(true, std::memory_order_release);
            result.eof = true;
            return result;
        }
        session.eof.store(true, std::memory_order_release);
        result.error = EPIPE;
        return result;
    }
}

/// TLS 写：整段写满或失败；超时按总预算而不是单次调用。
bool TlsWriteImpl(TlsSession& session, const std::atomic<bool>& closed,
                  const std::atomic<bool>& write_closed, SocketHandle fd,
                  const void* data, std::size_t length, int timeout_ms,
                  std::string* err) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    while (offset < length) {
        if (closed.load(std::memory_order_acquire) ||
            write_closed.load(std::memory_order_acquire)) {
            if (err != nullptr) {
                *err = "write: connection closed";
            }
            return false;
        }
        const std::size_t remaining = length - offset;
        const int chunk = remaining > static_cast<std::size_t>(INT_MAX)
                              ? INT_MAX
                              : static_cast<int>(remaining);
        int written = 0;
        int ssl_error = SSL_ERROR_NONE;
        {
            std::lock_guard<std::mutex> lock(session.io);
            if (session.eof.load(std::memory_order_acquire)) {
                if (err != nullptr) {
                    *err = "write: TLS connection closed";
                }
                return false;
            }
            ERR_clear_error();
            written = SSL_write(session.ssl, bytes + offset, chunk);
            if (written <= 0) {
                ssl_error = SSL_get_error(session.ssl, written);
            }
        }
        if (written > 0) {
            offset += static_cast<std::size_t>(written);
            continue;
        }
        if (ssl_error == SSL_ERROR_WANT_WRITE ||
            ssl_error == SSL_ERROR_WANT_READ) {
            const short events =
                ssl_error == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN;
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                if (err != nullptr) {
                    *err = "write: timeout";
                }
                return false;
            }
            const int wait_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                     now)
                    .count());
            const int poll_error =
                TcpConn::PollFd(fd, events, std::max(1, wait_ms));
            if (poll_error != 0) {
                if (err != nullptr) {
                    *err = "write: " + std::string(SockErrText(poll_error));
                }
                return false;
            }
            continue;
        }
        std::string detail = TlsErrorQueue();
        session.eof.store(true, std::memory_order_release);
        if (err != nullptr) {
            *err = detail.empty() ? "write: TLS error" : "write: TLS: " + detail;
        }
        return false;
    }
    return true;
}

/// 发 close_notify（尽力而为；不等待对端回包）。
void TlsShutdownImpl(TlsSession& session) {
    if (session.shutdown_sent.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    std::lock_guard<std::mutex> lock(session.io);
    ERR_clear_error();
    (void)SSL_shutdown(session.ssl);
}

/// 握手失败日志限流（端口扫描/健康检查会打大量半开连接）。
void LogTlsHandshakeFailure(const std::string& detail) {
    static std::atomic<std::uint64_t> count{0};
    const std::uint64_t value = count.fetch_add(1, std::memory_order_relaxed);
    if (value < 16 || value % 100 == 0) {
        std::fprintf(stderr, "tunnel TLS: 服务端握手失败: %s\n",
                     detail.c_str());
    }
}
#elif !defined(_WIN32)
// ============================================================================
// TLS 传输层（POSIX，GO2CPP_WITH_TLS=OFF：明文）
// ============================================================================
//
// 与 Windows 的 fail-closed 区别：Linux 发行版可以只装 OpenSSL 运行时而
// 不装 libssl-dev（或用户显式 -DGO2CPP_WITH_TLS=OFF），此时隧道仍应可用——
// 明文，而不是让 tunnel-server/client 直接链接失败。
//
// 但绝不假装加密：`GO2CPP_TUNNEL_TLS*` 一旦设置就被忽略，并在首次求值时
// 打一条 warning（进程内只打一次），调用方不会误以为流量已加密。
//
// 下面的桩只为保持与 TLS=ON 相同的调用点（Dial/Accept/Read/Write/Shutdown），
// `FindTlsSession` 恒返回 nullptr，因此 TLS 读写路径实际不可达。

struct TlsSession {};  ///< 明文构建不登记任何 TLS 会话

std::shared_ptr<TlsSession> FindTlsSession(SocketHandle) {
    return nullptr;
}

void UnregisterTlsSession(SocketHandle) {}

void TlsShutdownImpl(TlsSession&) {}

IoResult TlsReadImpl(TlsSession&, const std::atomic<bool>&, SocketHandle,
                     void*, std::size_t, int) {
    IoResult result;
    result.error = ENOTSUP;
    return result;
}

bool TlsWriteImpl(TlsSession&, const std::atomic<bool>&,
                  const std::atomic<bool>&, SocketHandle, const void*,
                  std::size_t, int, std::string* err) {
    if (err != nullptr) {
        *err = "write: TLS 未编译（GO2CPP_WITH_TLS=OFF）";
    }
    return false;
}

/// `GO2CPP_TUNNEL_TLS*` 在明文构建里被忽略：首次求值时警告一次。
void WarnTlsIgnoredOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::fprintf(stderr,
                     "tunnel TLS: 本构建 GO2CPP_WITH_TLS=OFF，"
                     "GO2CPP_TUNNEL_TLS* 环境变量已忽略，连接走明文\n");
    });
}

/// 是否设置了「要求 TLS」的环境变量（服务端/客户端两类都算）。
bool TlsEnvRequested() {
    const char* const names[] = {"GO2CPP_TUNNEL_TLS",
                                 "GO2CPP_TUNNEL_TLS_SERVER",
                                 "GO2CPP_TUNNEL_TLS_CERT",
                                 "GO2CPP_TUNNEL_TLS_KEY"};
    for (const char* name : names) {
        const char* value = std::getenv(name);
        if (value != nullptr && value[0] != '\0') {
            return true;
        }
    }
    return false;
}

struct TlsServerConfig {
    bool enabled = false;
    std::vector<std::uint16_t> ports;  ///< 空 = 所有监听端口都要求 TLS
    int handshake_timeout_ms = 5000;
};

const TlsServerConfig& ServerTlsConfig() {
    static const TlsServerConfig config = [] {
        if (TlsEnvRequested()) {
            WarnTlsIgnoredOnce();
        }
        return TlsServerConfig{};
    }();
    return config;
}

bool ServerTlsForPort(std::uint16_t) {
    (void)ServerTlsConfig();
    return false;
}

struct TlsClientConfig {
    bool enabled = false;
    std::string server;  ///< host:port；只对匹配目标的 Dial 启用 TLS
    std::string ca;
    std::string server_name;
    bool insecure = false;
    int handshake_timeout_ms = 5000;
};

const TlsClientConfig& ClientTlsConfig() {
    static const TlsClientConfig config = [] {
        if (TlsEnvRequested()) {
            WarnTlsIgnoredOnce();
        }
        return TlsClientConfig{};
    }();
    return config;
}

std::shared_ptr<TlsSession> TlsClientHandshake(SocketHandle,
                                               const std::string&,
                                               std::string* err) {
    if (err != nullptr) {
        *err = "TLS 未编译（GO2CPP_WITH_TLS=OFF）";
    }
    return nullptr;
}

std::shared_ptr<TlsSession> TlsServerHandshake(SocketHandle, std::string* err) {
    if (err != nullptr) {
        *err = "TLS 未编译（GO2CPP_WITH_TLS=OFF）";
    }
    return nullptr;
}

void LogTlsHandshakeFailure(const std::string&) {}
#endif  // !defined(_WIN32) && GO2CPP_WITH_TLS

#if defined(_WIN32)
// ============================================================================
// TLS 传输层（Windows / Schannel）
// ============================================================================
//
// 与 POSIX 的 OpenSSL 层同一接入点：Dial 建连后、Accept 返回前握手；
// 握手成功后 Read/Write/Shutdown 自动走 Schannel，mux/relay 零改动。
// 状态机与证书逻辑在 `tls_schannel.hpp`；本块只做 env 解析、fd→会话注册表
// 与调用点转发。
//
// 配置（环境变量；CLI `--tls*` 在 Windows 上仍由 *_main.cpp 拒绝，见报告）：
//   服务端：GO2CPP_TUNNEL_TLS=1
//           GO2CPP_TUNNEL_TLS_CERT=<PEM 证书链>
//           GO2CPP_TUNNEL_TLS_KEY=<PEM 私钥（RSA）>
//           GO2CPP_TUNNEL_TLS_PORTS=<要求 TLS 的监听端口，逗号分隔；缺省全部>
//           GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS=<默认 5000>
//   客户端：GO2CPP_TUNNEL_TLS=1
//           GO2CPP_TUNNEL_TLS_SERVER=<host:port；仅该目标 TLS，缺省 fail-closed>
//           GO2CPP_TUNNEL_TLS_CA=<CA PEM；缺省系统信任库>
//           GO2CPP_TUNNEL_TLS_INSECURE=1（跳过校验，仅测试）
//           GO2CPP_TUNNEL_TLS_SERVER_NAME=<SNI/校验名；缺省 host>
//
// 线程模型与 POSIX 一致：Schannel context 不是线程安全的，Read/Write 的
// SSPI 调用在 `Session::io` 内串行化；socket recv/send 与 poll 在锁外，
// 因此读等待不会挡住写线程。

/// 读取环境变量（空字符串表示未设置）。
std::string WinTlsEnv(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

/// 解析布尔环境变量（1/true/on/yes，忽略大小写；与 POSIX 版语义一致）。
bool WinTlsEnvFlag(const char* name) {
    std::string value = WinTlsEnv(name);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value == "1" || value == "true" || value == "on" || value == "yes";
}

/// 解析正整数环境变量（毫秒等）；非法时回退 `fallback`。
int WinTlsEnvInt(const char* name, int fallback) {
    const std::string text = WinTlsEnv(name);
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || parsed <= 0 || parsed > 600000) {
        return fallback;
    }
    return static_cast<int>(parsed);
}

/// 解析逗号分隔的端口列表。
std::vector<std::uint16_t> WinTlsPorts(const std::string& ports) {
    std::vector<std::uint16_t> result;
    std::size_t start = 0;
    while (!ports.empty() && start < ports.size()) {
        const std::size_t comma = ports.find(',', start);
        const std::string piece = ports.substr(
            start, comma == std::string::npos ? std::string::npos
                                              : comma - start);
        if (!piece.empty()) {
            const long port = std::strtol(piece.c_str(), nullptr, 10);
            if (port > 0 && port <= 65535) {
                result.push_back(static_cast<std::uint16_t>(port));
            }
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return result;
}

/// 服务端配置：开关、端口集合、证书/私钥路径、握手超时。
struct WinTlsServerConfig {
    bool enabled = false;
    std::vector<std::uint16_t> ports;
    std::string cert;
    std::string key;
    int handshake_timeout_ms = 5000;
};

/// 服务端 TLS 配置（进程级缓存；与 POSIX 的 ServerTlsConfig 同源环境变量）。
const WinTlsServerConfig& WinServerTlsConfig() {
    static const WinTlsServerConfig config = [] {
        WinTlsServerConfig cfg;
        cfg.enabled = WinTlsEnvFlag("GO2CPP_TUNNEL_TLS");
        cfg.cert = WinTlsEnv("GO2CPP_TUNNEL_TLS_CERT");
        cfg.key = WinTlsEnv("GO2CPP_TUNNEL_TLS_KEY");
        cfg.ports = WinTlsPorts(WinTlsEnv("GO2CPP_TUNNEL_TLS_PORTS"));
        cfg.handshake_timeout_ms =
            WinTlsEnvInt("GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS", 5000);
        if (cfg.enabled && (cfg.cert.empty() || cfg.key.empty())) {
            std::fprintf(stderr,
                         "tunnel TLS: GO2CPP_TUNNEL_TLS=1 但缺少 "
                         "GO2CPP_TUNNEL_TLS_CERT/GO2CPP_TUNNEL_TLS_KEY，"
                         "TLS 监听将拒绝连接（fail-closed）\n");
        }
        return cfg;
    }();
    return config;
}

/// 该监听端口是否要求 TLS（开关打开且未指定 PORTS 时全部要求）。
bool WinServerTlsForPort(std::uint16_t port) {
    const WinTlsServerConfig& config = WinServerTlsConfig();
    if (!config.enabled) {
        return false;
    }
    if (config.ports.empty()) {
        return true;
    }
    return std::find(config.ports.begin(), config.ports.end(), port) !=
           config.ports.end();
}

/// 客户端配置：开关、目标 host:port、CA、SNI/校验名、insecure、超时。
struct WinTlsClientConfig {
    bool enabled = false;
    std::string server;
    std::string ca;
    std::string server_name;
    bool insecure = false;
    int handshake_timeout_ms = 5000;
};

/// 客户端 TLS 配置（进程级缓存；与 POSIX 的 ClientTlsConfig 同源环境变量）。
const WinTlsClientConfig& WinClientTlsConfig() {
    static const WinTlsClientConfig config = [] {
        WinTlsClientConfig cfg;
        cfg.enabled = WinTlsEnvFlag("GO2CPP_TUNNEL_TLS");
        cfg.server = WinTlsEnv("GO2CPP_TUNNEL_TLS_SERVER");
        cfg.ca = WinTlsEnv("GO2CPP_TUNNEL_TLS_CA");
        cfg.server_name = WinTlsEnv("GO2CPP_TUNNEL_TLS_SERVER_NAME");
        cfg.insecure = WinTlsEnvFlag("GO2CPP_TUNNEL_TLS_INSECURE");
        cfg.handshake_timeout_ms =
            WinTlsEnvInt("GO2CPP_TUNNEL_TLS_HANDSHAKE_TIMEOUT_MS", 5000);
        if (cfg.enabled && cfg.server.empty()) {
            std::fprintf(stderr,
                         "tunnel TLS: GO2CPP_TUNNEL_TLS=1 但缺少 "
                         "GO2CPP_TUNNEL_TLS_SERVER，Dial 将拒绝明文回退\n");
        }
        return cfg;
    }();
    return config;
}

/// 本次 Dial 的目标是否要求 TLS。配置缺失时返回 true（fail-closed）。
bool WinClientTlsRequired(const std::string& host, std::uint16_t port) {
    const WinTlsClientConfig& config = WinClientTlsConfig();
    if (!config.enabled) {
        return false;
    }
    if (config.server.empty()) {
        return true;
    }
    return config.server == host + ":" + std::to_string(port);
}

/// fd → Schannel 会话注册表（与 POSIX 的 TlsRegistry 同职责）。
using TlsSession = schannel::Session;

std::mutex& WinTlsRegistryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<SocketHandle, std::shared_ptr<TlsSession>>& WinTlsRegistry() {
    static std::unordered_map<SocketHandle, std::shared_ptr<TlsSession>> registry;
    return registry;
}

std::shared_ptr<TlsSession> FindTlsSession(SocketHandle fd) {
    std::lock_guard<std::mutex> lock(WinTlsRegistryMutex());
    auto& registry = WinTlsRegistry();
    const auto it = registry.find(fd);
    return it == registry.end() ? nullptr : it->second;
}

void RegisterTlsSession(SocketHandle fd, std::shared_ptr<TlsSession> session) {
    std::lock_guard<std::mutex> lock(WinTlsRegistryMutex());
    WinTlsRegistry()[fd] = std::move(session);
}

void UnregisterTlsSession(SocketHandle fd) {
    std::shared_ptr<TlsSession> released;
    {
        std::lock_guard<std::mutex> lock(WinTlsRegistryMutex());
        auto& registry = WinTlsRegistry();
        const auto it = registry.find(fd);
        if (it == registry.end()) {
            return;
        }
        released = std::move(it->second);
        registry.erase(it);
    }
    // 会话析构（DeleteSecurityContext/证书释放）在注册表锁外执行。
}

/// 客户端握手并登记会话；失败返回 nullptr。
std::shared_ptr<TlsSession> TlsClientHandshake(SocketHandle fd,
                                               const std::string& host,
                                               std::string* err) {
    const WinTlsClientConfig& config = WinClientTlsConfig();
    schannel::ClientConfig schannel_config;
    schannel_config.ca_path = config.ca;
    schannel_config.server_name = config.server_name;
    schannel_config.insecure = config.insecure;
    schannel_config.handshake_timeout_ms = config.handshake_timeout_ms;
    auto session = schannel::ClientHandshake(fd, host, schannel_config, err);
    if (session) {
        RegisterTlsSession(fd, session);
    }
    return session;
}

/// 服务端握手并登记会话；失败返回 nullptr。
std::shared_ptr<TlsSession> TlsServerHandshake(SocketHandle fd,
                                               std::string* err) {
    const WinTlsServerConfig& config = WinServerTlsConfig();
    schannel::ServerConfig schannel_config;
    schannel_config.cert_path = config.cert;
    schannel_config.key_path = config.key;
    schannel_config.handshake_timeout_ms = config.handshake_timeout_ms;
    auto session = schannel::ServerHandshake(fd, schannel_config, err);
    if (session) {
        RegisterTlsSession(fd, session);
    }
    return session;
}

IoResult TlsReadImpl(TlsSession& session, const std::atomic<bool>& closed,
                     SocketHandle fd, void* data, std::size_t length,
                     int timeout_ms) {
    return schannel::Read(session, closed, fd, data, length, timeout_ms);
}

bool TlsWriteImpl(TlsSession& session, const std::atomic<bool>& closed,
                  const std::atomic<bool>& write_closed, SocketHandle fd,
                  const void* data, std::size_t length, int timeout_ms,
                  std::string* err) {
    return schannel::Write(session, closed, write_closed, fd, data, length,
                           timeout_ms, err);
}

void TlsShutdownImpl(TlsSession& session) {
    schannel::Shutdown(session);
}

/// 握手失败日志限流（端口扫描/健康检查会打大量半开连接；与 POSIX 版同策略）。
void LogTlsHandshakeFailure(const std::string& detail) {
    static std::atomic<std::uint64_t> count{0};
    const std::uint64_t value = count.fetch_add(1, std::memory_order_relaxed);
    if (value < 16 || value % 100 == 0) {
        std::fprintf(stderr, "tunnel TLS: 服务端握手失败: %s\n",
                     detail.c_str());
    }
}
#endif  // defined(_WIN32)

}  // namespace


/// 一个方向的 pump 结局。
struct PumpOutcome {
    bool clean_eof = false;  ///< 读到 EOF（正常收尾，应半关闭反方向）。
    bool failed = false;     ///< 读/写失败（应全关两端）。
    std::string detail;      ///< 失败原因；成功时为空。
};

/// 单向泵：from -> to。返回结局，由 `RelayBytes` 决定收尾动作。
/// @param from [in] 数据来源；不拥有。
/// @param to [in] 数据目的端；不拥有。
/// @return 见 `PumpOutcome`；不抛异常。
static PumpOutcome PumpOne(TcpConn* from, TcpConn* to, int idle_timeout_ms) {
    PumpOutcome outcome;
    std::vector<char> buffer(32 * 1024);
    // T-05：半开连接（对端进程被 kill / NAT 静默丢包）会让 Read 永远 ETIMEDOUT
    // -> continue 无限循环，线程与两个 fd 永久占用。累计空闲时间，超过
    // idle_timeout_ms（<=0 表示不启用，保持旧行为）即按失败关闭。
    int idle_ms = 0;
    for (;;) {
        // 1 s 分片：超时只是「这段时间没数据」，不是连接故障。不能用 30 s
        // 单次超时当判据——请求发完到响应开始之间可以任意长（转码、冷查询）。
        const IoResult read = from->Read(buffer.data(), buffer.size(), 1000);
        if (read.eof) {
            outcome.clean_eof = true;
            return outcome;
        }
        if (read.error == ETIMEDOUT) {
            idle_ms += 1000;
            if (idle_timeout_ms > 0 && idle_ms >= idle_timeout_ms) {
                outcome.failed = true;
                outcome.detail = "idle timeout (" + std::to_string(idle_timeout_ms) + " ms)";
                return outcome;
            }
            continue;
        }
        idle_ms = 0;
        if (read.error == ECANCELED) {
            // 外部 Stop()/Shutdown() 收尾：按正常结束处理，不报失败。
            outcome.clean_eof = true;
            return outcome;
        }
        if (!read.ok()) {
            outcome.failed = true;
            outcome.detail = "read: " + SockErrText(read.error);
            return outcome;
        }
        if (read.count == 0) {
            continue;  // 长度 0 的读不产生进展，继续等（防御性）
        }
        std::string write_error;
        if (!to->WriteAll(buffer.data(), read.count, 30000, &write_error)) {
            outcome.failed = true;
            outcome.detail = std::move(write_error);
            return outcome;
        }
    }
}

/// 结束一个方向：正常 EOF 只半关闭目的端；失败则全关两端。
/// @param to [in] 本方向的写入端（不是读取端）；不拥有
/// @param outcome [in] `PumpOne` 的结局
static void FinishDirection(TcpConn* to, const PumpOutcome& outcome) {
    if (outcome.failed) {
        // 失败：两端全关，反方向阻塞中的 Read 立刻返回（它也会记失败）。
        to->Shutdown();
        return;
    }
    // 正常 EOF：本方向没有更多数据要写，对端应该看到 EOF（半关闭）。
    // 注意**不能**关 `to` 的读方向：反方向还要把 `to` 的数据写回 `from`。
    to->ShutdownWrite();
}

bool RelayBytes(TcpConn& a, TcpConn& b, std::string* err, int idle_timeout_ms) {
    std::atomic<bool> failed{false};
    std::mutex error_mutex;
    std::string first_error;
    auto record = [&](const PumpOutcome& outcome) {
        if (!outcome.failed) {
            return;
        }
        failed.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(error_mutex);
        if (first_error.empty()) {
            first_error = outcome.detail;
        }
    };
    std::thread other([&] {
        const PumpOutcome outcome = PumpOne(&b, &a, idle_timeout_ms);
        FinishDirection(&a, outcome);
        if (outcome.failed) {
            // 反方向的阻塞点也要立刻释放。
            a.Shutdown();
            b.Shutdown();
        }
        record(outcome);
    });
    const PumpOutcome outcome = PumpOne(&a, &b, idle_timeout_ms);
    FinishDirection(&b, outcome);
    if (outcome.failed) {
        a.Shutdown();
        b.Shutdown();
    }
    record(outcome);
    if (other.joinable()) {
        other.join();
    }
    // 两个方向都干净 EOF 才算成功；半关闭后两端仍可读，由调用方最终关闭。
    // 成功时保持 `err` 原值（与其它 API 的 out 参数约定一致）。
    if (failed.load(std::memory_order_acquire) && err != nullptr) {
        std::lock_guard<std::mutex> lock(error_mutex);
        *err = first_error;
    }
    return !failed.load(std::memory_order_acquire);
}


// ============================================================================
// TcpConn
// ============================================================================

int TcpConn::PollFd(SocketHandle fd, short events, int timeout_ms) {
#if !defined(_WIN32)
    // 协程上下文：等待必须让出 worker，不能阻塞线程。TLS 的
    // WANT_READ/WANT_WRITE（握手 / SSL_read / SSL_write）、明文的
    // Read/WriteAll/WriteV 全部经本函数等待——协程化这一个点即覆盖
    // 整条数据面（`tunnel-tls-coroutine.md` §4 方案 A 的落地）。
    if (concurrency::CoroutineRuntime::InFiber()) {
        return concurrency::CoroutineRuntime::WaitFd(fd, events, timeout_ms);
    }
#endif
    if (timeout_ms < 0) {
        for (;;) {
            const int rc = platform::WaitSocket(fd, events, -1);
            if (rc < 0 && SockErrno() == EINTR) {
                continue;
            }
            if (rc == 0) {
                return ETIMEDOUT;
            }
            if (rc < 0) {
                return SockErrno();
            }
            return 0;
        }
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return ETIMEDOUT;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - now)
                                   .count();
        const int rc =
            platform::WaitSocket(fd, events, static_cast<int>(remaining));
        if (rc < 0 && SockErrno() == EINTR) {
            continue;
        }
        if (rc == 0) {
            return ETIMEDOUT;
        }
        if (rc < 0) {
            return SockErrno();
        }
        return 0;
    }
}

TcpConn::Ptr TcpConn::Dial(const std::string& host, std::uint16_t port,
                           int timeout_ms, std::string* err) {
    sockaddr_storage storage{};
    socklen_t storage_length = 0;
    if (Resolve(host, port, false, SOCK_STREAM, &storage, &storage_length,
                err) != 0) {
        return nullptr;
    }
    const SocketHandle fd = platform::CreateSocket(storage.ss_family, SOCK_STREAM, 0);
    if (!IsValidSocket(fd)) {
        if (err != nullptr) {
            *err = "socket: " + std::string(SockErrText(SockErrno()));
        }
        return nullptr;
    }
    if (!ConfigureFd(fd)) {
        if (err != nullptr) {
            *err = "configure: " + std::string(SockErrText(SockErrno()));
        }
        platform::CloseSocket(fd);
        return nullptr;
    }
    const int connect_rc =
        ::connect(ToNative(fd), reinterpret_cast<const sockaddr*>(&storage),
                  storage_length);
    // 非阻塞 connect：Linux 报 EINPROGRESS，Windows 报 WSAEWOULDBLOCK
    // （WsaToErrno 归一后是 EAGAIN）。两者都表示「连接正在进行」，不能当失败。
    if (connect_rc != 0 && SockErrno() != EINPROGRESS &&
        SockErrno() != EAGAIN) {
        if (err != nullptr) {
            *err = "connect " + host + ":" + std::to_string(port) + ": " +
                   SockErrText(SockErrno());
        }
        platform::CloseSocket(fd);
        return nullptr;
    }
    if (connect_rc != 0) {
        const int poll_error = PollFd(fd, POLLOUT, timeout_ms);
        if (poll_error != 0) {
            if (err != nullptr) {
                // 区分「等满超时」与「poll 本身失败」：此前两者都写成
                // connect timeout，bench 里看到的是同一句话，无法判断是
                // 对端 accept 队列吃不下（真超时）还是 WSAPoll 报错。
                *err = poll_error == ETIMEDOUT
                           ? "connect timeout " + host + ":" +
                                 std::to_string(port)
                           : "connect poll: " + SockErrText(poll_error) + " " +
                                 host + ":" + std::to_string(port);
            }
            platform::CloseSocket(fd);
            return nullptr;
        }
        int pending = 0;
        // SO_ERROR 的读取走 platform 封装：Windows 的 getsockopt 值指针是
        // char*、长度是 int*，直接传 int*/socklen_t* 编不过。
        if (!platform::GetSocketOptionInt(static_cast<SocketHandle>(fd),
                                          SOL_SOCKET, SO_ERROR, &pending) ||
            pending != 0) {
            if (err != nullptr) {
                // SO_ERROR 在 Windows 上返回的是 WSA 原始码（如 10061），而
                // SockErrno() 已归一到 errno 域。这里先统一成 errno 再取文本；
                // 否则 msvcrt 的 strerror(10061) 只会打印 "Unknown error"。
                const int connect_error =
                    pending != 0 ? platform::WsaToErrno(pending) : SockErrno();
                *err = "connect " + host + ":" + std::to_string(port) + ": " +
                       SockErrText(connect_error);
            }
            platform::CloseSocket(fd);
            return nullptr;
        }
    }
    Ptr conn(new TcpConn(fd));
#if !defined(_WIN32)
    if (ClientTlsConfig().enabled) {
        const TlsClientConfig& tls_config = ClientTlsConfig();
        if (tls_config.server.empty()) {
            if (err != nullptr) {
                *err = "TLS 客户端配置错误: GO2CPP_TUNNEL_TLS=1 但未设置 "
                       "GO2CPP_TUNNEL_TLS_SERVER（拒绝明文回退）";
            }
            conn->Shutdown();
            return nullptr;
        }
        if (tls_config.server == host + ":" + std::to_string(port)) {
            std::string tls_error;
            if (!TlsClientHandshake(conn->handle(), host, &tls_error)) {
                if (err != nullptr) {
                    *err = "TLS " + host + ":" + std::to_string(port) + ": " +
                           tls_error;
                }
                conn->Shutdown();
                return nullptr;
            }
        }
    }
#endif
#if defined(_WIN32)
    // Windows：Schannel 握手；配置缺失/握手失败都 fail-closed。
    if (WinClientTlsRequired(host, port)) {
        std::string tls_error;
        if (!TlsClientHandshake(conn->handle(), host, &tls_error)) {
            if (err != nullptr) {
                *err = "TLS " + host + ":" + std::to_string(port) + ": " +
                       tls_error;
            }
            conn->Shutdown();
            return nullptr;
        }
    }
#endif
    return conn;
}

TcpConn::Ptr TcpConn::FromFd(SocketHandle fd) {
    if (!IsValidSocket(fd)) {
        return nullptr;
    }
    if (!ConfigureFd(fd)) {
        platform::CloseSocket(fd);
        return nullptr;
    }
    return Ptr(new TcpConn(fd));
}

TcpConn::~TcpConn() {
    Shutdown();
    UnregisterTlsSession(m_fd);
    if (IsValidSocket(m_fd)) {
        platform::CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
}

IoResult TcpConn::Read(void* data, std::size_t length, int timeout_ms) {
    IoResult result;
    if (data == nullptr && length != 0) {
        result.error = EINVAL;
        return result;
    }
    if (length == 0) {
        // 读 0 字节必须立即成功返回，不能走到 recv(fd, p, 0) ——那会返回 0，
        // 被下面的分支误判成「对端 FIN」，让调用方提前收尾。
        return result;
    }
    auto* bytes = static_cast<std::uint8_t*>(data);
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        return TlsReadImpl(*tls, m_closed, m_fd, data, length, timeout_ms);
    }
    std::size_t offset = 0;
    const auto deadline = timeout_ms < 0
                              ? std::chrono::steady_clock::time_point::max()
                              : std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (m_closed.load(std::memory_order_acquire)) {
            result.error = ECANCELED;
            result.count = offset;
            return result;
        }
        const int wait_ms =
            timeout_ms < 0 ? -1
                           : static_cast<int>(std::max<std::int64_t>(
                                 0, std::chrono::duration_cast<
                                        std::chrono::milliseconds>(
                                        deadline - std::chrono::steady_clock::now())
                                        .count()));
        const int poll_error = PollFd(m_fd, POLLIN, wait_ms);
        if (poll_error == ETIMEDOUT) {
            result.error = ETIMEDOUT;
            result.count = offset;
            return result;
        }
        if (poll_error != 0) {
            result.error = poll_error;
            result.count = offset;
            return result;
        }
        if (m_closed.load(std::memory_order_acquire)) {
            result.error = ECANCELED;
            result.count = offset;
            return result;
        }
        const ssize_t received =
            platform::Recv(m_fd, bytes + offset, length - offset, 0);
        if (received > 0) {
            result.count = offset + static_cast<std::size_t>(received);
            result.error = 0;
            return result;
        }
        if (received == 0) {
            result.count = offset;
            result.eof = true;
            return result;
        }
        if (SockErrno() == EINTR || SockErrno() == EAGAIN || SockErrno() == EWOULDBLOCK) {
            continue;
        }
        if (SockErrno() == ECONNRESET || SockErrno() == EPIPE) {
            // 对端重置按 EOF 处理：HTTP 场景下它等价于「连接没了」，
            // 让上层走正常收尾，而不是把整条隧道流标成故障。
            result.count = offset;
            result.eof = true;
            return result;
        }
        result.error = SockErrno();
        result.count = offset;
        return result;
    }
}

bool TcpConn::WriteAll(const void* data, std::size_t length, int timeout_ms,
                       std::string* err) {
    if (data == nullptr && length != 0) {
        if (err != nullptr) {
            *err = "write: null data";
        }
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    std::lock_guard<std::mutex> lock(m_write_mutex);
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        return TlsWriteImpl(*tls, m_closed, m_write_closed, m_fd, data, length,
                            timeout_ms, err);
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    while (offset < length) {
        if (write_closed()) {
            if (err != nullptr) {
                *err = "write: connection closed";
            }
            return false;
        }
        const ssize_t sent =
            platform::Send(m_fd, bytes + offset, length - offset, MSG_NOSIGNAL);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && SockErrno() == EINTR) {
            continue;
        }
        if (sent < 0 && SockErrno() != EAGAIN && SockErrno() != EWOULDBLOCK) {
            if (err != nullptr) {
                *err = "write: " + std::string(SockErrText(SockErrno()));
            }
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (err != nullptr) {
                *err = "write: timeout";
            }
            return false;
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count());
        const int poll_error = PollFd(m_fd, POLLOUT, std::max(1, wait_ms));
        if (poll_error != 0) {
            if (err != nullptr) {
                *err = "write: " + std::string(SockErrText(poll_error));
            }
            return false;
        }
    }
    return true;
}


bool TcpConn::WriteV(const struct iovec* iov, int count, int timeout_ms,
                     std::string* err) {
    constexpr int kMaxVectors = 64;
    if (count < 0 || (iov == nullptr && count != 0)) {
        if (err != nullptr) {
            *err = "writev: invalid iovec";
        }
        return false;
    }
    if (count > kMaxVectors) {
        if (err != nullptr) {
            *err = "writev: too many vectors";
        }
        return false;
    }
    if (count == 0) {
        return true;
    }
    // 本地副本：writev 的部分写会推进 iovec 前缀，调用方的数组必须保持只读。
    struct iovec local[kMaxVectors];
    std::memcpy(local, iov,
                sizeof(struct iovec) * static_cast<std::size_t>(count));
    int first = 0;
    int remaining = count;
    std::lock_guard<std::mutex> lock(m_write_mutex);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        // TLS 不支持 writev：按原顺序逐段 TlsWriteImpl，字节序不变。
        for (int index = 0; index < count; ++index) {
            if (local[index].iov_len == 0) {
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                if (err != nullptr) {
                    *err = "writev: timeout";
                }
                return false;
            }
            const int wait_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                     now)
                    .count());
            if (!TlsWriteImpl(*tls, m_closed, m_write_closed, m_fd,
                              local[index].iov_base, local[index].iov_len,
                              std::max(0, wait_ms), err)) {
                return false;
            }
        }
        return true;
    }
    while (remaining > 0) {
        if (write_closed()) {
            if (err != nullptr) {
                *err = "writev: connection closed";
            }
            return false;
        }
        // 跳过零长段：POSIX writev 会忽略它们；Windows 的逐段 send 若对
        // 零长段调 send() 会返回 0，被当成 EAGAIN 空转到超时。
        while (remaining > 0 && local[first].iov_len == 0) {
            ++first;
            --remaining;
        }
        if (remaining == 0) {
            return true;
        }
#if defined(_WIN32)
        // Windows 没有 writev（net_types 的替代实现固定返回 -1 + ENOSYS）。
        // 对 TCP 而言「一次 writev」与「逐段 send」的可观察结果一致：TCP 是
        // 字节流，接收方按字节读，分段只影响 TCP 段边界（POSIX writev 的
        // 原子性诉求只对 UDP 数据报有意义）。所以这里逐段 send 是正确的回退，
        // 不是「破坏语义的静默降级」——不修的话隧道数据面在 Windows 上必失败
        // （实测 `tunnel: send failed`）。
        const ssize_t sent =
            platform::Send(m_fd, local[first].iov_base, local[first].iov_len,
                           MSG_NOSIGNAL);
#else
        const ssize_t sent = ::writev(ToNative(m_fd), local + first, remaining);
#endif
        if (sent > 0) {
            auto left = static_cast<std::size_t>(sent);
            while (remaining > 0 &&
                   left >= static_cast<std::size_t>(local[first].iov_len)) {
                left -= static_cast<std::size_t>(local[first].iov_len);
                ++first;
                --remaining;
            }
            if (remaining > 0 && left > 0) {
                local[first].iov_base =
                    static_cast<std::uint8_t*>(local[first].iov_base) + left;
                local[first].iov_len -= left;
            }
            continue;
        }
        if (sent < 0 && SockErrno() == EINTR) {
            continue;
        }
        if (sent < 0 && SockErrno() != EAGAIN && SockErrno() != EWOULDBLOCK) {
            if (err != nullptr) {
                *err = "writev: " + std::string(SockErrText(SockErrno()));
            }
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (err != nullptr) {
                *err = "writev: timeout";
            }
            return false;
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count());
        const int poll_error = PollFd(m_fd, POLLOUT, std::max(1, wait_ms));
        if (poll_error != 0) {
            if (err != nullptr) {
                *err = "writev: " + std::string(SockErrText(poll_error));
            }
            return false;
        }
    }
    return true;
}

void TcpConn::Shutdown() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
#if !defined(_WIN32)
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        TlsShutdownImpl(*tls);
    }
#else
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        TlsShutdownImpl(*tls);
    }
#endif
    if (IsValidSocket(m_fd)) {
        (void)platform::ShutdownSocket(m_fd, SHUT_RDWR);
    }
}

void TcpConn::ShutdownWrite() noexcept {
    if (m_closed.load(std::memory_order_acquire)) {
        return;  // 全关已经覆盖写方向
    }
    if (m_write_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
#if !defined(_WIN32)
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        // TLS 没有半关闭：close_notify 即「写方向结束」，读方向继续可用。
        TlsShutdownImpl(*tls);
        return;
    }
#else
    if (const std::shared_ptr<TlsSession> tls = FindTlsSession(m_fd)) {
        TlsShutdownImpl(*tls);
        return;
    }
#endif
    if (IsValidSocket(m_fd)) {
        (void)platform::ShutdownSocket(m_fd, SHUT_WR);
    }
}

std::string TcpConn::PeerText() const {
    sockaddr_storage storage{};
    socklen_t length = sizeof(storage);
    if (::getpeername(ToNative(m_fd), reinterpret_cast<sockaddr*>(&storage), &length) !=
        0) {
        return {};
    }
    return FormatSockaddr(reinterpret_cast<const sockaddr*>(&storage), length);
}

std::string TcpConn::LocalText() const {
    sockaddr_storage storage{};
    socklen_t length = sizeof(storage);
    if (::getsockname(ToNative(m_fd), reinterpret_cast<sockaddr*>(&storage), &length) !=
        0) {
        return {};
    }
    return FormatSockaddr(reinterpret_cast<const sockaddr*>(&storage), length);
}

// ============================================================================
// TcpListener
// ============================================================================

TcpListener::Ptr TcpListener::Listen(const std::string& host,
                                     std::uint16_t port, std::string* err,
                                     int backlog) {
    sockaddr_storage storage{};
    socklen_t storage_length = 0;
    if (Resolve(host, port, true, SOCK_STREAM, &storage, &storage_length, err) !=
        0) {
        return nullptr;
    }
    const SocketHandle fd = platform::CreateSocket(storage.ss_family, SOCK_STREAM, 0);
    if (!IsValidSocket(fd)) {
        if (err != nullptr) {
            *err = "socket: " + std::string(SockErrText(SockErrno()));
        }
        return nullptr;
    }
    // socket_option.hpp 已提供 `SocketHandle` 重载：Windows 的 SOCKET 是 64 位，
    // 直接传句柄即可，不经 `int` 中转。
    (void)platform::SetReuseAddr(fd);  // Windows 用 SO_EXCLUSIVEADDRUSE
    if (!ConfigureFd(fd) ||
        ::bind(ToNative(fd), reinterpret_cast<const sockaddr*>(&storage), storage_length) !=
            0 ||
        ::listen(ToNative(fd), backlog) != 0) {
        if (err != nullptr) {
            *err = "listen " + host + ":" + std::to_string(port) + ": " +
                   SockErrText(SockErrno());
        }
        platform::CloseSocket(fd);
        return nullptr;
    }
    sockaddr_storage bound{};
    socklen_t bound_length = sizeof(bound);
    std::uint16_t bound_port = port;
    if (::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(&bound), &bound_length) ==
        0) {
        if (bound.ss_family == AF_INET) {
            bound_port = ntohs(reinterpret_cast<sockaddr_in*>(&bound)->sin_port);
        } else if (bound.ss_family == AF_INET6) {
            bound_port =
                ntohs(reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port);
        }
    }
    return Ptr(new TcpListener(fd, bound_port));
}

TcpListener::~TcpListener() {
    Close();
    if (IsValidSocket(m_fd)) {
        platform::CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
}

TcpConn::Ptr TcpListener::Accept(int timeout_ms) {
    for (;;) {
        if (m_closed.load(std::memory_order_acquire)) {
            return nullptr;
        }
        const int poll_error =
            TcpConn::PollFd(m_fd, POLLIN, std::max(0, timeout_ms));
        if (poll_error != 0) {
            return nullptr;
        }
        if (m_closed.load(std::memory_order_acquire)) {
            return nullptr;
        }
        sockaddr_storage storage{};
        socklen_t length = sizeof(storage);
        // platform::Accept 在 Linux 上用 accept4(SOCK_CLOEXEC)，其它平台用
        // accept + fcntl，Windows 用 accept（句柄默认不可继承）。
        const SocketHandle accepted = platform::Accept(
            m_fd, reinterpret_cast<sockaddr*>(&storage), &length);
        if (!IsValidSocket(accepted)) {
            if (SockErrno() == EINTR || SockErrno() == EAGAIN || SockErrno() == EWOULDBLOCK) {
                continue;
            }
            return nullptr;
        }
        // 不能经 `int` 中转：Windows 的 SOCKET 是 64 位，截断后句柄永久失效。
        TcpConn::Ptr conn = TcpConn::FromFd(accepted);
        if (conn) {
#if !defined(_WIN32)
            if (ServerTlsForPort(m_port)) {
                std::string tls_error;
                if (!TlsServerHandshake(conn->handle(), &tls_error)) {
                    LogTlsHandshakeFailure(tls_error);
                    conn->Shutdown();
                    continue;
                }
            }
#endif
#if defined(_WIN32)
            if (WinServerTlsForPort(m_port)) {
                // Schannel 握手；失败关闭连接并继续 accept，绝不把明文
                // 连接交给上层（fail-closed）。
                std::string tls_error;
                if (!TlsServerHandshake(conn->handle(), &tls_error)) {
                    LogTlsHandshakeFailure(tls_error);
                    conn->Shutdown();
                    continue;
                }
            }
#endif
            return conn;
        }
    }
}

void TcpListener::Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (IsValidSocket(m_fd)) {
        (void)platform::ShutdownSocket(m_fd, SHUT_RDWR);
    }
}

// ============================================================================
// SocketStream
// ============================================================================

SocketStream::SocketStream(TcpConn::Ptr conn, int read_timeout_ms)
    : m_conn(std::move(conn)), m_read_timeout_ms(read_timeout_ms) {}

int SocketStream::NativeFd() const noexcept {
    return m_conn ? m_conn->fd() : -1;
}

streams::ReadResult SocketStream::Read(char* data, std::size_t size) {
    if (!m_conn) {
        return {0, NewError("tunnel: null connection")};
    }
    for (;;) {
        const IoResult result = m_conn->Read(data, size, m_read_timeout_ms);
        if (result.ok()) {
            return {result.count, nullptr};
        }
        if (result.eof) {
            return {0, streams::IoEof()};
        }
        if (result.error == ETIMEDOUT) {
            // 空闲不是失败：继续等，直到数据、EOF 或 Close()。
            continue;
        }
        if (result.error == ECANCELED) {
            return {0, NewError("tunnel: stream closed")};
        }
        return {0, NewError("tunnel: read: " + SockErrText(result.error))};
    }
}

streams::WriteResult SocketStream::Write(const char* data, std::size_t size) {
    if (!m_conn) {
        return {0, NewError("tunnel: null connection")};
    }
    std::string error;
    if (!m_conn->WriteAll(data, size, 30000, &error)) {
        return {0, NewError("tunnel: " + error)};
    }
    return {size, nullptr};
}

ErrorPtr SocketStream::Close() {
    if (m_conn) {
        m_conn->Shutdown();
    }
    return nullptr;
}

// ============================================================================
// PrefixedStream
// ============================================================================

PrefixedStream::PrefixedStream(relay::Stream* inner, std::string prefix)
    : m_inner(inner), m_prefix(std::move(prefix)) {}

streams::ReadResult PrefixedStream::Read(char* data, std::size_t size) {
    if (m_offset < m_prefix.size()) {
        const std::size_t take = std::min(size, m_prefix.size() - m_offset);
        std::memcpy(data, m_prefix.data() + m_offset, take);
        m_offset += take;
        if (m_offset == m_prefix.size()) {
            m_prefix.clear();
            m_prefix.shrink_to_fit();
            m_offset = 0;
        }
        return {take, nullptr};
    }
    return m_inner->Read(data, size);
}

streams::WriteResult PrefixedStream::Write(const char* data, std::size_t size) {
    return m_inner->Write(data, size);
}

ErrorPtr PrefixedStream::Close() { return m_inner->Close(); }

// ============================================================================
// EofClosingStream
// ============================================================================

EofClosingStream::EofClosingStream(relay::Stream* inner, relay::Stream* peer)
    : m_inner(inner), m_peer(peer) {}

streams::ReadResult EofClosingStream::Read(char* data, std::size_t size) {
    streams::ReadResult result = m_inner->Read(data, size);
    if (result.count == 0 && result.error && Is(result.error, streams::IoEof())) {
        // 本端读到 EOF：让对端也跟着结束，否则 RelayPipe 的另一方向永远等不到
        // 数据、Run() 不返回（HTTP 连接关闭时的常见泄漏）。
        if (m_peer != nullptr) {
            (void)m_peer->Close();
        }
    }
    return result;
}

streams::WriteResult EofClosingStream::Write(const char* data, std::size_t size) {
    return m_inner->Write(data, size);
}

ErrorPtr EofClosingStream::Close() { return m_inner->Close(); }

}  // namespace tunnel
}  // namespace go2cpp
