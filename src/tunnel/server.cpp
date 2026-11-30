/**
 * @file server.cpp
 * @brief `TunnelServer` 实现：控制端口握手 + 公网 HTTP 路由 + RelayPipe 中继。
 *
 * @details 公网连接的完整路径：
 *
 * ```
 *   浏览器 TCP ──▶ ReadHttpHead（只读第一个请求头）
 *                 ├─ 命中隧道? ──否──▶ 目录页 / 404（直接写响应并关闭）
 *                 └─ 是 ──▶ MuxSession::OpenStream() ──▶ OPEN 帧 → 客户端
 *                            ├─ 请求行/头重写（路径剥前缀、X-Forwarded-*）
 *                            └─ PrefixedStream(重写头 + 已预读 body)
 *                               RelayPipe(公网 socket ⇄ MuxStream)
 * ```
 *
 * `RelayPipe` 复用 `include/go2cpp/relay/relay_pipe.hpp`：双向中继 + 有界队列
 * 背压 + 写 deadline。这里只负责把「两端 Stream」配对并起停。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/tunnel/server.hpp"

#include "go2cpp/relay/splice_pipe.hpp"

#include "go2cpp/hash/sha256.hpp"
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket / CloseSocket
#include <cerrno>
#include "go2cpp/logging/log.hpp"
#include <cstdio>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#if !defined(_WIN32)
#include <sys/resource.h>  // getrlimit(RLIMIT_NPROC)：线程资源健康检查
#endif
#include <deque>
#include <cstring>
#include <fstream>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>

namespace go2cpp {
namespace tunnel {
namespace {

/// 请求头上限；超过直接 400，避免恶意客户端撑爆内存。
constexpr std::size_t kMaxHttpHead = 64U * 1024U;
/// 请求头读取超时（毫秒）。
constexpr int kHeadTimeoutMs = 10000;
/// 单次 `recv` 缓冲。
constexpr std::size_t kReadBuffer = 16U * 1024U;

/// 内部运维端点的保留前缀；租户子域名不得占用（见 IsReservedSubdomain）。
constexpr const char kInternalPathPrefix[] = "/__tunnel__/";
/// 内部保留路径段（不带斜杠）。
constexpr const char kReservedSegment[] = "__tunnel__";
/// 指标端点路径（Prometheus 文本格式 0.0.4）。
constexpr const char kMetricsPath[] = "/__tunnel__/metrics";
/// 状态端点路径（JSON）。
constexpr const char kStatusPath[] = "/__tunnel__/status";

/// tunnel 指标名与 HELP：InitMetrics 与 BuildMetricsText 共用，避免两处漂移。
constexpr const char kMetricConnectionsName[] =
    "go2cpp_tunnel_connections_total";
constexpr const char kMetricConnectionsHelp[] =
    "Public HTTP connections accepted";
constexpr const char kMetricStreamsName[] = "go2cpp_tunnel_streams_total";
constexpr const char kMetricStreamsHelp[] = "Tunnel streams opened";
constexpr const char kMetricAuthFailuresName[] =
    "go2cpp_tunnel_auth_failures_total";
constexpr const char kMetricAuthFailuresHelp[] = "Rejected tunnel handshakes";
constexpr const char kMetricSpawnFailuresName[] =
    "go2cpp_tunnel_spawn_failures_total";
constexpr const char kMetricSpawnFailuresHelp[] =
    "Worker thread creation failures (connection rejected)";
constexpr const char kMetricStreamsRejectedName[] =
    "go2cpp_tunnel_streams_rejected_total";
constexpr const char kMetricStreamsRejectedHelp[] =
    "Streams rejected at the per-tunnel concurrency limit";
constexpr const char kMetricActiveConnectionsName[] =
    "go2cpp_tunnel_active_connections";
constexpr const char kMetricActiveConnectionsHelp[] =
    "Currently held connection slots (control + data + public)";
constexpr const char kMetricActiveStreamsName[] =
    "go2cpp_tunnel_active_streams";
constexpr const char kMetricActiveStreamsHelp[] =
    "Currently active tunnel streams (mux + raw)";
constexpr const char kMetricBytesInName[] = "go2cpp_tunnel_bytes_in_total";
constexpr const char kMetricBytesInHelp[] = "Bytes public -> tunnel";
constexpr const char kMetricBytesOutName[] = "go2cpp_tunnel_bytes_out_total";
constexpr const char kMetricBytesOutHelp[] = "Bytes tunnel -> public";
constexpr const char kMetricOnlineName[] = "go2cpp_tunnel_online";
constexpr const char kMetricOnlineHelp[] = "Currently online tunnels";
/// C2：per-token ACL 拒绝次数（注册侧 + 公网 403 合计）。
constexpr const char kMetricAclDeniedName[] = "go2cpp_tunnel_acl_denied_total";
constexpr const char kMetricAclDeniedHelp[] =
    "Control registrations / public requests rejected by per-token ACL";

/// 内部保留子域名：租户不得占用 `/__tunnel__` 这个路径段。
///
/// @details 当前 `IsValidSubdomain` 只允许 [a-z0-9-]，带下划线的名字本来
///          就注册不进来；这里仍显式拒绝，作为保留前缀的**唯一权威**——
///          将来若放宽字符集，不会出现「租户 `__tunnel__` 先被路由匹配、
///          运维端点被遮蔽」的歧义。
bool IsReservedSubdomain(const std::string& subdomain) {
    return subdomain.compare(0, sizeof(kReservedSegment) - 1,
                             kReservedSegment) == 0;
}

/// 读取 counter 快照；指针为空（InitMetrics 异常）时按 0 处理。
std::uint64_t CounterValue(const go2cpp::metrics::Counter* counter) {
    return counter != nullptr ? counter->Value() : std::uint64_t{0};
}

/// 发送拒绝 ACK 后的优雅关闭：先半关写方向（FIN 排在 ACK 之后），再把对端
/// 已发出但服务端还没读的字节（通常是紧跟 AUTH 的 HELLO）读空，最后全关。
///
/// @details Windows 上直接 `shutdown(SD_BOTH)` / `closesocket` 时若接收缓冲
///          仍有未读字节，内核会发 RST；RST 会让客户端丢掉刚入缓冲的
///          `HELLO_ACK`，只观察到「连接断开」→ 把确定性拒绝误判成网络故障而
///          无限重连（P1-01 的 Windows 形态，2026-11-13 实测）。
void GracefulRejectClose(const TcpConn::Ptr& conn) {
    if (!conn) {
        return;
    }
    conn->ShutdownWrite();
    std::uint8_t buffer[4096];
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(200);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now())
                .count();
        if (remaining <= 0) {
            break;
        }
        const IoResult result =
            conn->Read(buffer, sizeof(buffer), static_cast<int>(remaining));
        if (!result.ok()) {
            break;  // EOF / 超时 / 错误：已无 unread 数据可保护
        }
    }
    conn->Shutdown();
}

/// 小写化（ASCII）。
std::string ToLower(std::string text) {
    for (char& character : text) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return text;
}

/// 去掉首尾空白。
std::string Trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

/// 解析后的 HTTP 请求头。
struct HttpHead {
    std::string method;
    std::string target;
    std::string version;
    std::vector<std::pair<std::string, std::string>> headers;
};

/// 解析 Content-Length 十进制值；缺失/非法返回 -1（视为未知长度，走 mux）。
std::int64_t ParseContentLengthValue(const std::string& text) {
    if (text.empty()) {
        return -1;
    }
    std::int64_t value = 0;
    for (char character : text) {
        if (character < '0' || character > '9') {
            return -1;
        }
        value = value * 10 + (character - '0');
        if (value > (std::int64_t{1} << 40)) {  // >1 TiB 视为未知，防溢出
            return -1;
        }
    }
    return value;
}

/// 取 header 值（大小写不敏感）；不存在返回空。
std::string GetHeader(const HttpHead& head, const std::string& name) {
    const std::string wanted = ToLower(name);
    for (const auto& header : head.headers) {
        if (ToLower(header.first) == wanted) {
            return header.second;
        }
    }
    return {};
}

/// 是否存在某个 header。
bool HasHeader(const HttpHead& head, const std::string& name) {
    return !GetHeader(head, name).empty();
}

/// 解析请求头；畸形返回 false。
bool ParseHttpHead(const std::string& raw, HttpHead* out) {
    HttpHead head;
    std::size_t offset = 0;
    bool first = true;
    while (offset < raw.size()) {
        const std::size_t line_end = raw.find("\r\n", offset);
        if (line_end == std::string::npos) {
            break;
        }
        const std::string line = raw.substr(offset, line_end - offset);
        offset = line_end + 2;
        if (line.empty()) {
            break;
        }
        if (first) {
            const std::size_t first_space = line.find(' ');
            const std::size_t second_space =
                first_space == std::string::npos
                    ? std::string::npos
                    : line.find(' ', first_space + 1);
            if (first_space == std::string::npos ||
                second_space == std::string::npos) {
                return false;
            }
            head.method = line.substr(0, first_space);
            head.target =
                line.substr(first_space + 1, second_space - first_space - 1);
            head.version = line.substr(second_space + 1);
            if (head.method.empty() || head.target.empty()) {
                return false;
            }
            first = false;
            continue;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) {
            continue;  // 容错：忽略畸形行（例如 obs-fold 的续行）
        }
        head.headers.emplace_back(line.substr(0, colon),
                                  Trim(line.substr(colon + 1)));
    }
    if (first) {
        return false;
    }
    *out = std::move(head);
    return true;
}

/// Host 去端口并小写。
std::string NormalizeHost(const std::string& host) {
    std::string value = ToLower(Trim(host));
    if (value.empty()) {
        return value;
    }
    if (value.front() == '[') {  // [::1]:8443
        const std::size_t close = value.find(']');
        if (close != std::string::npos) {
            return value.substr(0, close + 1);
        }
        return value;
    }
    const std::size_t colon = value.rfind(':');
    if (colon != std::string::npos &&
        value.find(':') == colon) {  // 只有一个冒号 → host:port
        const bool digits =
            std::all_of(value.begin() + static_cast<std::ptrdiff_t>(colon) + 1,
                        value.end(),
                        [](char character) { return character >= '0' && character <= '9'; });
        if (digits) {
            value.resize(colon);
        }
    }
    return value;
}

/// --domain 模式下，内部运维端点的 Host 是否属于本服务。
///
/// @details 反代（nginx/caddy）转发到本机时来源恒为回环，仅凭
///          IsLoopbackPeer 无法区分「本机运维」与「任意 Host 的探针」，
///          因此 --domain 模式必须再校验 Host 归属。按 NormalizeHost
///          去端口/小写后，接受：
///            1) display_host（索引页与 public_url 使用的主机名）；
///            2) --domain 本身（运维常用 apex 访问）；
///            3) 其任意子域（本域所有名字归同一管理员，反代常用
///               tunnel.example.com 这类子域转发）。
///          空 Host 或外部域返回 false，调用方回 403。
bool InternalHostAllowed(const std::string& raw_host,
                         const std::string& domain,
                         const std::string& display_host) {
    const std::string host = NormalizeHost(raw_host);
    if (host.empty()) {
        return false;  // 无 Host 无法确认归属，失败关闭
    }
    if (host == NormalizeHost(display_host)) {
        return true;
    }
    const std::string base = ToLower(Trim(domain));
    if (base.empty()) {
        return true;  // 路径模式不受 Host 约束（调用点已短路，兜底放行）
    }
    if (host == base) {
        return true;
    }
    const std::string suffix = "." + base;
    return host.size() > suffix.size() &&
           host.compare(host.size() - suffix.size(), suffix.size(), suffix) ==
               0;
}

/// 从 target 里抽出 path+query（去掉 absolute-form 的 scheme/host）。
std::string ExtractPath(const std::string& target) {
    std::string path = target;
    const std::size_t scheme = path.find("://");
    if (scheme != std::string::npos) {
        const std::size_t slash = path.find('/', scheme + 3);
        path = slash == std::string::npos ? "/" : path.substr(slash);
    }
    if (path.empty() || path.front() != '/') {
        path = "/" + path;
    }
    const std::size_t fragment = path.find('#');
    if (fragment != std::string::npos) {
        path.resize(fragment);
    }
    return path;
}

/// 构造一段 HTTP 文本响应。
std::string BuildResponse(int code, const char* reason,
                          const std::string& content_type,
                          const std::string& body) {
    std::string response = "HTTP/1.1 " + std::to_string(code) + " " + reason +
                           "\r\nContent-Type: " + content_type +
                           "\r\nContent-Length: " + std::to_string(body.size()) +
                           "\r\nConnection: close\r\n\r\n";
    response += body;
    return response;
}

/// HTML 转义（目录页里的子域名/地址都来自对端，必须转义）。
std::string HtmlEscape(const std::string& text) {
    std::string escaped;
    escaped.reserve(text.size());
    for (char character : text) {
        switch (character) {
            case '&':
                escaped += "&amp;";
                break;
            case '<':
                escaped += "&lt;";
                break;
            case '>':
                escaped += "&gt;";
                break;
            case '"':
                escaped += "&quot;";
                break;
            case '\'':
                escaped += "&#39;";
                break;
            default:
                escaped += character;
                break;
        }
    }
    return escaped;
}

/// 毫秒时间戳（steady）。
std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 协程感知的读写（定义在 SendResponse 之前，这里先声明：ReadHttpHead 在
// 文件里出现得更早）。
IoResult FiberRead(const TcpConn::Ptr& conn, void* data, std::size_t length,
                   int timeout_ms);
bool FiberWriteAll(const TcpConn::Ptr& conn, const void* data,
                   std::size_t length, int timeout_ms);

/// 先把请求头读出来；`*extra` 是多读的 body 字节（不能丢）。
bool ReadHttpHead(TcpConn::Ptr conn, std::string* head, std::string* extra,
                  std::string* err) {
    std::string buffer;
    std::vector<char> chunk(kReadBuffer);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kHeadTimeoutMs);
    while (buffer.find("\r\n\r\n") == std::string::npos) {
        if (buffer.size() > kMaxHttpHead) {
            if (err != nullptr) {
                *err = "request head too large";
            }
            return false;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            if (err != nullptr) {
                *err = "request head timeout";
            }
            return false;
        }
        const IoResult result = FiberRead(conn, chunk.data(), chunk.size(), 2000);
        if (result.ok()) {
            buffer.append(chunk.data(), result.count);
            continue;
        }
        if (result.eof) {
            if (err != nullptr) {
                *err = "connection closed before request head";
            }
            return false;
        }
        if (result.error == ETIMEDOUT) {
            continue;
        }
        if (err != nullptr) {
            *err = "read fail: " + std::to_string(result.error);
        }
        return false;
    }
    const std::size_t end = buffer.find("\r\n\r\n") + 4;
    *head = buffer.substr(0, end);
    *extra = buffer.substr(end);
    return true;
}

/// 生成重写后的请求头字节。
/// @param tls [in] 公网连接是否 TLS：决定 `X-Forwarded-Proto` 的协议。
std::string RewriteRequestHead(const HttpHead& head, const std::string& path,
                               const std::string& peer_ip,
                               const std::string& prefix, bool force_close,
                               bool tls) {
    std::string out;
    out.reserve(head.target.size() + 512);
    out += head.method;
    out += ' ';
    out += path;
    out += ' ';
    out += head.version;
    out += "\r\n";
    const std::string host = GetHeader(head, "host");
    bool forwarded_for = false;
    for (const auto& header : head.headers) {
        const std::string lower = ToLower(header.first);
        if (lower == "connection" && force_close) {
            continue;  // 统一在末尾改写成 close
        }
        out += header.first;
        out += ": ";
        out += header.second;
        if (lower == "x-forwarded-for") {
            forwarded_for = true;
            if (!header.second.empty()) {
                out += ", ";
            }
            out += peer_ip;
        }
        out += "\r\n";
    }
    if (!forwarded_for) {
        out += "X-Forwarded-For: " + peer_ip + "\r\n";
    }
    if (!HasHeader(head, "x-forwarded-proto")) {
        out += tls ? "X-Forwarded-Proto: https\r\n"
                   : "X-Forwarded-Proto: http\r\n";
    }
    if (!host.empty() && !HasHeader(head, "x-forwarded-host")) {
        out += "X-Forwarded-Host: " + host + "\r\n";
    }
    if (!prefix.empty()) {
        out += "X-Forwarded-Prefix: " + prefix + "\r\n";
    }
    if (force_close) {
        out += "Connection: close\r\n";
    }
    out += "\r\n";
    return out;
}

/// 是否要求 TLS（`GO2CPP_TUNNEL_TLS` 为真）。
///
/// @details TLS 下数据面**必须**保持「每连接一线程」：fd 上是密文，
///          `SSL_read/SSL_write` 的等待不能交给协程（直接 recv 会读到
///          密文），而 net.cpp 不在本次改动范围内。TLS 压测规模小，线程
///          模式可接受。
bool TlsEnabledFromEnv() {
    const char* value = std::getenv("GO2CPP_TUNNEL_TLS");
    if (value == nullptr) {
        return false;
    }
    const std::string text = ToLower(value);
    return text == "1" || text == "true" || text == "on" || text == "yes";
}

/// 该端口是否被 `GO2CPP_TUNNEL_TLS_PORTS` 选中（空/未设置 = 全部端口）。
///
/// @details 与 net.cpp 的 `ServerTlsForPort` 同一份环境变量与语义；这里
///          重复解析是为了让 server 模块能对外报告「公网是否 TLS」，而不
///          依赖 net.cpp 的匿名命名空间实现（net.cpp 属只读范围）。
bool TlsPortListedFromEnv(std::uint16_t port) {
    const char* value = std::getenv("GO2CPP_TUNNEL_TLS_PORTS");
    if (value == nullptr || *value == '\0') {
        // 缺省 = 所有监听端口都要求 TLS（net.cpp 的安全默认）。
        return true;
    }
    const std::string list = value;
    std::size_t start = 0;
    for (;;) {
        const std::size_t comma = list.find(',', start);
        const std::string piece = list.substr(
            start, comma == std::string::npos ? std::string::npos
                                              : comma - start);
        if (!piece.empty()) {
            const long parsed = std::strtol(piece.c_str(), nullptr, 10);
            if (parsed == static_cast<long>(port)) {
                return true;
            }
        }
        if (comma == std::string::npos) {
            return false;
        }
        start = comma + 1;
    }
}

/// 公网端口是否走 TLS（TLS 总开关打开且端口集合覆盖它）。
bool PublicPortTlsFromEnv(std::uint16_t port) {
    return TlsEnabledFromEnv() && TlsPortListedFromEnv(port);
}

/// 线程资源健康检查（T-03 语义在协程模式下的保留）。
///
/// @details 协程模式不再为每条连接创建线程，但「进程已经建不出线程」仍是
///          不可运维状态：MuxSession / accept 之外的按需线程都会失败。旧
///          实现用 `RLIMIT_NPROC` 注入验证「资源耗尽 → 503」；这里保留同一
///          可观测语义——只有确实设置了 NPROC 上限时才真的探测一次线程创建，
///          正常部署（无限）只是一次 getrlimit，零额外线程。
bool ThreadCreationAvailable() {
#if defined(_WIN32)
    // Windows 没有 `RLIMIT_NPROC`；协程模式也不再为每条连接建线程。若继续走
    // 下面的 create+join 探测，等于每连接一次线程创建（实测 1000 并发 6032
    // 线程的元凶之一），必须短路。真正的线程耗尽会由 accept/worker 线程的
    // 创建失败在启动期暴露。
    return true;
#else
    struct rlimit limit {};
    if (::getrlimit(RLIMIT_NPROC, &limit) != 0 ||
        limit.rlim_cur == RLIM_INFINITY) {
        return true;
    }
    try {
        std::thread probe([] {});
        probe.join();
        return true;
    } catch (...) {
        return false;
    }
#endif
}

/// 协程感知的读：协程上下文里直接 recv + `WaitFd()`（让出 CPU），否则走
/// 协程感知的读：协程上下文里直接 recv + `WaitFd()`（让出 CPU），否则走
/// `TcpConn::Read`（TLS / 线程模式）。
IoResult FiberRead(const TcpConn::Ptr& conn, void* data, std::size_t length,
                   int timeout_ms) {
    IoResult result;
    if (!conn) {
        result.error = EBADF;
        return result;
    }
    if (length == 0) {
        return result;
    }
    if (!detail::FiberRuntime::InFiber()) {
        return conn->Read(data, length, timeout_ms);
    }
    auto* bytes = static_cast<std::uint8_t*>(data);
    const auto deadline =
        timeout_ms < 0
            ? std::chrono::steady_clock::time_point::max()
            : std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (conn->closed()) {
            result.error = ECANCELED;
            return result;
        }
        const auto received = platform::Recv(conn->handle(), bytes, length, 0);
        if (received > 0) {
            result.count = static_cast<std::size_t>(received);
            return result;
        }
        if (received == 0) {
            result.eof = true;
            return result;
        }
        const int error = detail::LastSocketError();
        if (error == EINTR) {
            continue;
        }
        if (error == ECONNRESET || error == EPIPE) {
            result.eof = true;
            return result;
        }
        if (error != EAGAIN && error != EWOULDBLOCK) {
            result.error = error;
            return result;
        }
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
        const int waited =
            detail::FiberRuntime::WaitFd(conn->handle(), POLLIN, wait_ms);
        if (waited == 0 || waited == ETIMEDOUT) {
            continue;
        }
        result.error = waited;
        return result;
    }
}

/// 协程感知的「写满」：与 `TcpConn::WriteAll` 语义一致，只有等待方式不同。
bool FiberWriteAll(const TcpConn::Ptr& conn, const void* data,
                   std::size_t length, int timeout_ms) {
    if (!conn) {
        return false;
    }
    if (!detail::FiberRuntime::InFiber()) {
        return conn->WriteAll(data, length, timeout_ms, nullptr);
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeout_ms));
    while (offset < length) {
        if (conn->write_closed()) {
            return false;
        }
        const auto sent = platform::Send(conn->handle(), bytes + offset,
                                         length - offset, MSG_NOSIGNAL);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            continue;
        }
        const int error = detail::LastSocketError();
        if (sent < 0 && error == EINTR) {
            continue;
        }
        if (sent < 0 && error != EAGAIN && error != EWOULDBLOCK) {
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count());
        const int waited = detail::FiberRuntime::WaitFd(
            conn->handle(), POLLOUT, std::max(1, wait_ms));
        if (waited != 0 && waited != ETIMEDOUT) {
            return false;
        }
    }
    return true;
}

/// 向公网连接写一段响应并关闭。
/// 向公网连接写一段响应并关闭。
void SendResponse(TcpConn::Ptr conn, int code, const char* reason,
                  const std::string& content_type, const std::string& body) {
    const std::string response = BuildResponse(code, reason, content_type, body);
    (void)FiberWriteAll(conn, response.data(), response.size(), 10000);
    conn->Shutdown();
}

/// 在「隧道 → 浏览器」的写路径上解析响应头，判定响应结束；结束后主动
/// shutdown 公网连接并关闭隧道流。
///
/// @details 为什么需要它：HTTP/1.0 客户端（以及只按 EOF 判断响应结束的
///          客户端）会一直等 FIN。若只依赖浏览器主动关连接，隧道流会挂到
///          心跳超时。这里在**写路径**上判断"数据已经全部写进 socket"再关闭，
///          既不会截断响应，也不依赖客户端行为。
///
///          **无响应体的响应不能按 `Content-Length` 计数（P0-1/T-01）**：
///          HEAD 响应的 `Content-Length` 描述的是等价 GET 的体积，body 永远
///          不会到达；204/205/304 按 RFC 7230 §3.3.3 也一定没有 body。这三类
///          必须在**响应头写完时**立即结束，否则流一直挂到客户端关连接——
///          路径模式下每条流占 1 个 mux 流 + 6 条线程，一个每分钟一次的 HEAD
///          探针约 4.3 h 耗尽默认 256 流，之后全站 503（无自愈）。
class ResponseCompletionGuard final : public relay::Stream {
public:
    /**
     * @brief 构造写路径守卫。
     *
     * @param inner [in] 下层公网写流（如 `PrefixedStream`）；不可为 nullptr，仅借用。
     * @param peer [in] 对端隧道流；完成时由本类 `Close()`，可为 nullptr（跳过），仅借用。
     * @param enabled [in] 是否启用完成检测——路径模式（`strip_prefix` 且非 Host 模式）
     *        为 true；Host 模式一个流承载多个 keep-alive 响应，不能用单响应判定关闭。
     * @param request_has_no_body [in] 请求方法是否为 HEAD——RFC 7231 §4.3.2 规定
     *        其响应不得有 body，头写完即结束。
     *
     * ## 定位
     * 流完成的**唯一主动触发点**（客户端断开 / 隧道 EOF 由 `EofClosingStream`
     * 兜底）。漏判会永久占用一条流与 6 条线程，最终 256 流耗尽、全站 503。
     *
     * ## 并发/失败语义
     * - 调用约束：只在 `Write` 的调用线程（RelayPipe 公网写方向）内触发。
     * - 失败语义：`Finish()` 幂等；`Close()`/`Write()` 的错误全部丢弃，不抛异常。
     * - 不变量：`m_complete == true` 后不再解析任何字节，两个端点都已关闭。
     */
    ResponseCompletionGuard(relay::Stream* inner, relay::Stream* peer,
                            bool enabled, bool request_has_no_body)
        : m_inner(inner),
          m_peer(peer),
          m_enabled(enabled),
          m_request_has_no_body(request_has_no_body) {}

    streams::ReadResult Read(char* data, std::size_t size) override {
        return m_inner->Read(data, size);
    }

    streams::WriteResult Write(const char* data, std::size_t size) override {
        const streams::WriteResult result = m_inner->Write(data, size);
        if (result.ok() && m_enabled && result.count != 0) {
            Feed(reinterpret_cast<const std::uint8_t*>(data), result.count);
        }
        return result;
    }

    ErrorPtr Close() override { return m_inner->Close(); }

private:
    void Feed(const std::uint8_t* data, std::size_t length) {
        if (m_complete || m_disabled) {
            return;
        }
        if (!m_header_done) {
            m_head.append(reinterpret_cast<const char*>(data), length);
            // 一次 Write 可能携带多个响应头（100-continue 之后紧跟最终响应），
            // 因此循环解析，直到需要更多字节、判定完成或放弃检测。
            for (;;) {
                const std::size_t end = m_head.find("\r\n\r\n");
                if (end == std::string::npos) {
                    if (m_head.size() > 65536) {
                        m_disabled = true;
                    }
                    return;
                }
                const std::string head = ToLower(m_head.substr(0, end));
                const int status = ParseStatus(head);
                // step1: 无 body 响应（HEAD 请求 / 204 / 205 / 304）——响应头
                // 写完即代表响应结束。不能按 Content-Length 等 body：HEAD 的
                // CL 描述的是等价 GET 的体积，body 永远不会来（P0-1 的根因）。
                if (m_request_has_no_body || StatusHasNoBody(status)) {
                    Finish();
                    return;
                }
                // step2: 1xx 是中间响应（100 Continue / 103 Early Hints），后面
                // 一定还有最终响应头；既不能当结束（会截断响应），也不能当最终
                // 头（1xx 没有 Content-Length，会把流挂死）。丢掉它继续解析。
                if (status >= 100 && status < 200) {
                    m_head.erase(0, end + 4);
                    continue;
                }
                // step3: chunked 需要完整的块解析，交给连接关闭兜底。
                if (head.find("transfer-encoding: chunked") !=
                    std::string::npos) {
                    m_disabled = true;
                    return;
                }
                // step4: 无 Content-Length 的响应只能靠 EOF 定界（HTTP/1.0
                // 语义），同样交给连接关闭兜底。
                const std::string key = "content-length:";
                const std::size_t position = head.find(key);
                if (position == std::string::npos) {
                    m_disabled = true;
                    return;
                }
                // step5: 按 Content-Length 计数；CL=0 时 Consume(0) 立即完成。
                std::size_t begin = position + key.size();
                while (begin < head.size() &&
                       (head[begin] == ' ' || head[begin] == '\t')) {
                    ++begin;
                }
                const char* digits = head.c_str() + begin;
                char* stop = nullptr;
                m_remaining = std::strtoull(digits, &stop, 10);
                if (stop == digits) {
                    m_disabled = true;
                    return;
                }
                m_has_length = true;
                m_header_done = true;
                Consume(m_head.size() - (end + 4));
                return;
            }
        }
        Consume(length);
    }

    /// 从响应头首行解析状态码；非 HTTP 响应返回 0（按未知处理，退回
    /// Content-Length 逻辑）。
    static int ParseStatus(const std::string& head_lower) {
        const std::size_t space = head_lower.find(' ');
        if (space == std::string::npos) {
            return 0;
        }
        const char* digits = head_lower.c_str() + space + 1;
        char* stop = nullptr;
        const long value = std::strtol(digits, &stop, 10);
        if (stop == digits || value < 100 || value > 999) {
            return 0;
        }
        return static_cast<int>(value);
    }

    /// 该状态码按 RFC 7230 §3.3.3 一定没有响应体（1xx 是中间响应，另行处理）。
    static bool StatusHasNoBody(int status) {
        return status == 204 || status == 205 || status == 304;
    }

    /// 结束本流：先关隧道流（让对端收尾），再 shutdown 公网连接。
    void Finish() {
        if (m_complete) {
            return;
        }
        m_complete = true;
        // 数据已经写进 socket 发送缓冲；先关隧道流（让对端收尾），
        // 再 shutdown 公网连接（shutdown 会先发完缓冲再 FIN，不会截断）。
        if (m_peer != nullptr) {
            (void)m_peer->Close();
        }
        (void)m_inner->Close();
    }

    void Consume(std::size_t length) {
        if (!m_has_length || m_complete) {
            return;
        }
        const std::size_t take = std::min(length, m_remaining);
        m_remaining -= take;
        if (m_remaining != 0) {
            return;
        }
        Finish();
    }

    relay::Stream* m_inner;
    relay::Stream* m_peer;
    bool m_enabled;
    bool m_request_has_no_body;
    bool m_header_done = false;
    bool m_has_length = false;
    bool m_disabled = false;
    bool m_complete = false;
    std::uint64_t m_remaining = 0;
    std::string m_head;
};


/**
 * @brief 单向数据流的半关闭协调状态（relay 路径接线，C40）。
 *
 * @details 一条双向中继的两个方向各自持有一份：源端读到 EOF 时，必须等
 *          **该方向已读出的字节全部写入目的端**之后，才能把 EOF 传播为
 *          目的端的写半关闭（`ShutdownWrite`）。否则控制帧会超过排队中的
 *          DATA（`MuxStream::ShutdownWrite` 走独立控制帧队列），对端先看到
 *          EOF、再丢弃晚到的 DATA，响应被截断（§8.2 #3 的同类问题）。
 */
struct HalfCloseLink {
    /// 本方向从源端读出的字节数。
    std::atomic<std::uint64_t> read_bytes{0};
    /// 本方向已成功写入目的端的字节数。
    std::atomic<std::uint64_t> written_bytes{0};
    /// 源端是否已干净 EOF。
    std::atomic<bool> read_eof{false};
    /// `shutdown_write` 是否已执行（CAS 保证只执行一次）。
    std::atomic<bool> shutdown_started{false};
    /// 把 EOF 传播为目的端写方向关闭的动作（幂等）。
    std::function<void()> shutdown_write;

    /// 若「已 EOF 且已读字节全部写完」，执行一次写半关闭。
    void TryShutdown() {
        if (!read_eof.load(std::memory_order_acquire)) {
            return;
        }
        if (written_bytes.load(std::memory_order_acquire) <
            read_bytes.load(std::memory_order_acquire)) {
            return;
        }
        bool expected = false;
        if (!shutdown_started.compare_exchange_strong(expected, true,
                                                      std::memory_order_acq_rel)) {
            return;
        }
        if (shutdown_write) {
            shutdown_write();
        }
    }
};

/**
 * @brief 在 relay 读写路径上统计字节并传播写半关闭的适配器（C40）。
 *
 * @details `RelayPipe`/`FiberRelay` 只做字节搬运；旧实现用
 *          `EofClosingStream` 把「读到 EOF」翻译成「全关对端」，HTTP/1.1
 *          的「客户端关请求、服务端回响应」因此被砍断。本类把 EOF 翻译成
 *          目的端的**写半关闭**：读方向继续可用，反方向仍能回写，直到双方
 *          都 EOF 才由调用方全关。
 *
 * ## 与 `FiberRelay` 的 `dst->Close()` 兼容
 * `FiberRelay` 在每方向读到 EOF 后会对目的端调用 `Close()`（见
 * `server.hpp`）。`half_close_on_eof=true` 时，本类在该方向已干净 EOF 的
 * 情况下把它降级为写半关闭（幂等）；失败/取消路径（未 EOF）仍然全关。
 * 线程模式走 `RelayPipe`（正常 EOF 不调用 Close），该开关为 false，
 * `Close()` 保持全关，取消路径能可靠打断阻塞读。
 */
class HalfCloseTap final : public relay::Stream {
public:
    /**
     * @param inner [in] 底层流；仅借用，调用方保证生命周期覆盖 RelayPipe。
     * @param read_link [in] 本方向（本流作为源端）的半关闭状态；可空。
     * @param write_link [in] 本方向（本流作为目的端）的半关闭状态；可空。
     * @param half_close_on_eof [in] 是否把 `Close()` 在干净 EOF 时降级为
     *        写半关闭（协程 `FiberRelay` 的收尾语义）。
     */
    HalfCloseTap(relay::Stream* inner, HalfCloseLink* read_link,
                 HalfCloseLink* write_link, bool half_close_on_eof)
        : m_inner(inner),
          m_read_link(read_link),
          m_write_link(write_link),
          m_half_close_on_eof(half_close_on_eof) {}

    /// @brief 读取；EOF 时在字节追平后传播写半关闭。
    streams::ReadResult Read(char* data, std::size_t size) override {
        const streams::ReadResult result = m_inner->Read(data, size);
        if (m_read_link != nullptr) {
            if (result.count > 0) {
                m_read_link->read_bytes.fetch_add(result.count,
                                                  std::memory_order_release);
            }
            if (result.count == 0 && result.error &&
                Is(result.error, streams::IoEof())) {
                m_read_link->read_eof.store(true, std::memory_order_release);
                m_read_link->TryShutdown();
            }
        }
        return result;
    }

    /// @brief 写入；累计目的端已写字节并尝试传播本方向的 EOF。
    streams::WriteResult Write(const char* data, std::size_t size) override {
        const streams::WriteResult result = m_inner->Write(data, size);
        if (m_write_link != nullptr && result.ok() && result.count > 0) {
            m_write_link->written_bytes.fetch_add(result.count,
                                                   std::memory_order_release);
            m_write_link->TryShutdown();
        }
        return result;
    }

    /// @brief 关闭；协程模式干净 EOF 的后处理降级为写半关闭，其余全关。
    ErrorPtr Close() override {
        if (m_half_close_on_eof && m_write_link != nullptr &&
            m_write_link->read_eof.load(std::memory_order_acquire)) {
            m_write_link->TryShutdown();
            return nullptr;
        }
        return m_inner->Close();
    }

    int NativeFd() const noexcept override { return m_inner->NativeFd(); }

private:
    relay::Stream* m_inner;
    HalfCloseLink* m_read_link;
    HalfCloseLink* m_write_link;
    bool m_half_close_on_eof;
};


/// 路由结果。
struct RouteResult {
    bool matched = false;
    std::string subdomain;
    std::string path;
    std::string prefix;
    bool host_mode = false;
    /// 路径第一段（即使没命中隧道也保留，用于把 404 升级成 502）。
    std::string candidate;
};

/// 从 `ip:port` 里取出 IP（IPv6 原样返回）。
std::string HostOnly(const std::string& ip_port) {
    const std::size_t colon = ip_port.rfind(':');
    if (colon == std::string::npos) {
        return ip_port;
    }
    if (ip_port.find(':') != colon) {
        return ip_port;  // IPv6 字面量，保留完整文本
    }
    return ip_port.substr(0, colon);
}

/// JSON 字符串转义（只处理引号、反斜杠与控制字符）。
std::string JsonEscape(const std::string& text) {
    std::string escaped;
    escaped.reserve(text.size() + 8);
    for (char character : text) {
        if (character == '"') {
            escaped.push_back('\\');
            escaped.push_back('"');
        } else if (character == '\\') {
            escaped.push_back('\\');
            escaped.push_back('\\');
        } else if (static_cast<unsigned char>(character) < 0x20U) {
            escaped.push_back('?');
        } else {
            escaped.push_back(character);
        }
    }
    return escaped;
}

/// 会话绑定 id 的域前缀；客户端实现必须逐字节一致（见 `MakeSessionId`）。
constexpr char kSessionIdDomain[] = "go2cpp-tunnel-session-v1";

/// 小写 hex 编码。
std::string ToHex(const std::uint8_t* data, std::size_t length) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out(length * 2, '\0');
    for (std::size_t index = 0; index < length; ++index) {
        out[index * 2] = kDigits[data[index] >> 4U];
        out[index * 2 + 1] = kDigits[data[index] & 0x0FU];
    }
    return out;
}

/// 常量时间字符串比较（长度不同直接 false；token/session id 比较专用）。
bool ConstantTimeEquals(const std::string& left, const std::string& right) {
    if (left.size() != right.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference |= static_cast<unsigned char>(left[index] ^ right[index]);
    }
    return difference == 0;
}

/**
 * @brief token + 子域 → 会话绑定 id（32 个小写 hex 字符）。
 *
 * @details 公式（客户端必须一致）：
 *          `sha256("go2cpp-tunnel-session-v1" \x1f token \x1f subdomain)`
 *          取前 16 字节。绑定 `token + subdomain`：不知道 token 算不出来，
 *          token 相同但子域不同的数据连接也互不通用。token 为空返回空串。
 */
std::string DeriveSessionId(const std::string& token,
                            const std::string& subdomain) {
    if (token.empty()) {
        return {};
    }
    std::string material(kSessionIdDomain);
    material.push_back('\x1f');
    material += token;
    material.push_back('\x1f');
    material += subdomain;
    const auto digest = hash::Sha256::Digest(hash::ByteSpan(
        reinterpret_cast<std::uint8_t*>(material.data()), material.size()));
    return ToHex(digest.data(), 16U);
}

/**
 * @brief 从 `ip:port` 文本判断来源是否回环地址。
 *
 * @details `TcpConn::PeerText()` 返回 `inet_ntop` 结果 + `:port`：IPv4 是
 *          `127.0.0.1:1234`，IPv6 是 `::1:1234`（无方括号）。这里只取
 *          **最后一个冒号**之前的地址部分，因此 v4-mapped 文本
 *          `::ffff:127.0.0.1:1234` 也能正确归类。
 *
 *          判定失败（空串、无冒号、非 127/8 也非 ::1）一律按**非回环**处理：
 *          内部端点的默认策略必须失败关闭，不能因解析异常放开鉴权。
 */
bool IsLoopbackPeer(const std::string& peer_text) {
    const std::size_t colon = peer_text.rfind(':');
    if (colon == std::string::npos) {
        return false;
    }
    std::string host = peer_text.substr(0, colon);
    // IPv6 回环：inet_ntop 通常输出 `::1`，全写形式一并接受。
    if (host == "::1" || host == "0:0:0:0:0:0:0:1") {
        return true;
    }
    // IPv4-mapped IPv6：双栈监听时 IPv4 客户端会以 `::ffff:a.b.c.d` 出现。
    constexpr const char kV4MappedPrefix[] = "::ffff:";
    if (host.compare(0, sizeof(kV4MappedPrefix) - 1, kV4MappedPrefix) == 0) {
        host.erase(0, sizeof(kV4MappedPrefix) - 1);
    }
    // RFC 1122：127.0.0.0/8 全部是回环地址。
    return host.size() >= 4 && host.compare(0, 4, "127.") == 0;
}

// ============================================================================
// C2 per-token ACL：解析与匹配
//
// 参照工业界做法（详见 docs/reports/t3/tunnel-acl-plan.md）：
//   - nginx http_access_module：cidr 规则是「按来源 IP 的 allow 列表」；
//   - Kubernetes Ingress / Traefik ipWhiteList：CIDR 列表 + 默认拒绝；
//   - libcurl CURLOPT_PROXYAUTH/HTTPAUTH：凭证与认证方式分离——本实现里
//     token 是凭证（PSK 挑战应答），ACL 是授权策略，两者独立配置。
// ============================================================================

/// ACL 文件上限；超过直接拒绝启动（防止误配设备文件/超大文件）。
constexpr std::size_t kMaxAclFileBytes = 1024U * 1024U;

/// ACL 文本去空白：比 Trim 多处理 CR/LF（文件按行解析）。
std::string TrimAclText(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end) {
        const char character = text[begin];
        if (character != ' ' && character != '\t' && character != '\r' &&
            character != '\n') {
            break;
        }
        ++begin;
    }
    while (end > begin) {
        const char character = text[end - 1];
        if (character != ' ' && character != '\t' && character != '\r' &&
            character != '\n') {
            break;
        }
        --end;
    }
    return text.substr(begin, end - begin);
}

/**
 * @brief 从 `PeerText()` 的 `ip:port` 里取出纯 IP 文本（v4 / v6 通用）。
 *
 * @details 与 `HostOnly` 的区别：IPv6 的 `::1:1234` 有多个冒号，`HostOnly`
 *          会原样返回「地址+端口」，拿去做 CIDR 匹配必然失败。这里固定按
 *          **最后一个冒号**切分；末尾不是 1–5 位十进制端口时保守返回原串
 *          （调用方按不匹配处理，失败关闭）。
 */
std::string PeerAddressOnly(const std::string& peer_text) {
    if (peer_text.empty()) {
        return peer_text;
    }
    std::string text = peer_text;
    if (text.front() == '[') {
        const std::size_t close = text.find(']');
        if (close != std::string::npos) {
            return text.substr(1, close - 1);
        }
    }
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos) {
        return text;
    }
    const std::string port = text.substr(colon + 1);
    if (port.empty() || port.size() > 5U ||
        port.find_first_not_of("0123456789") != std::string::npos) {
        return text;
    }
    return text.substr(0, colon);
}

/// 解析 `10.0.0.0/8`、`127.0.0.1`、`2001:db8::/32` 形式的 CIDR 规则。
bool ParseAclCidr(const std::string& text, detail::TunnelAclCidr* out) {
    if (out == nullptr || text.empty()) {
        return false;
    }
    const std::size_t slash = text.find('/');
    const std::string raw_address =
        TrimAclText(text.substr(0, slash == std::string::npos ? text.size()
                                                              : slash));
    // 允许 `cidr:[::1]/128` 的方括号写法：规则本身用 ':' 分隔类型，IPv6
    // 地址里的 ':' 会让 `cidr:::1/128` 难以阅读（两种写法都支持）。
    std::string address = raw_address;
    if (address.size() >= 2U && address.front() == '[' &&
        address.back() == ']') {
        address = address.substr(1, address.size() - 2U);
    }
    if (address.empty()) {
        return false;
    }
    detail::TunnelAclCidr rule;
    int max_bits = 0;
    struct in_addr v4 {};
    struct in6_addr v6 {};
    if (::inet_pton(AF_INET, address.c_str(), &v4) == 1) {
        std::memcpy(rule.prefix, &v4, sizeof(v4));
        rule.family = AF_INET;
        max_bits = 32;
    } else if (::inet_pton(AF_INET6, address.c_str(), &v6) == 1) {
        std::memcpy(rule.prefix, &v6, sizeof(v6));
        rule.family = AF_INET6;
        max_bits = 128;
    } else {
        return false;
    }
    int bits = max_bits;
    if (slash != std::string::npos) {
        const std::string bits_text = TrimAclText(text.substr(slash + 1));
        if (bits_text.empty()) {
            return false;
        }
        char* end = nullptr;
        const unsigned long value = std::strtoul(bits_text.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' ||
            value > static_cast<unsigned long>(max_bits)) {
            return false;
        }
        bits = static_cast<int>(value);
    }
    rule.bits = static_cast<std::uint8_t>(bits);
    // 归零 host 位：CIDR 是「前 bits 位相等」，保留掩码外的位会让
    // `10.0.0.5/8` 变成只匹配 10.0.0.5（与 nginx allow 语义不一致）。
    const std::size_t full = static_cast<std::size_t>(bits) / 8U;
    const unsigned remainder = static_cast<unsigned>(bits) % 8U;
    if (remainder != 0U) {
        rule.prefix[full] &= static_cast<std::uint8_t>(0xFFU << (8U - remainder));
    }
    for (std::size_t index = full + (remainder != 0U ? 1U : 0U); index < 16U;
         ++index) {
        rule.prefix[index] = 0;
    }
    *out = rule;
    return true;
}

/// 域模式合法性：只允许 `*`（任意）、`*.suffix`（一个或多个左侧标签）
/// 或精确主机名；`*` 出现在其它位置一律拒绝（避免「看似通配实则不生效」）。
bool IsValidAclDomainPattern(const std::string& pattern) {
    if (pattern.empty() || pattern.size() > 253U) {
        return false;
    }
    for (char character : pattern) {
        if (character == ' ' || character == '\t' || character == '/' ||
            character == ':') {
            return false;
        }
    }
    if (pattern == "*") {
        return true;
    }
    if (pattern.front() == '*') {
        if (pattern.size() < 3U || pattern[1] != '.') {
            return false;
        }
        const std::string suffix = pattern.substr(2);
        return !suffix.empty() && suffix.find('*') == std::string::npos &&
               suffix.front() != '.' && suffix.back() != '.';
    }
    return pattern.find('*') == std::string::npos;
}

/// `*.example.com` 按 nginx 语义匹配 `a.example.com` 与 `a.b.example.com`，
/// 但不匹配裸 `example.com`（与 K8s Ingress 的单标签实现不同，见设计文档）。
bool AclDomainPatternMatches(const std::string& pattern,
                             const std::string& host) {
    if (pattern == "*") {
        return true;
    }
    if (pattern.size() > 2U && pattern[0] == '*' && pattern[1] == '.') {
        const std::string suffix = pattern.substr(1);  // ".example.com"
        return host.size() > suffix.size() &&
               host.compare(host.size() - suffix.size(), suffix.size(),
                            suffix) == 0;
    }
    return pattern == host;
}

/// 把 ACL 文本切成条目：换行或 `;` 分隔；`#` 开头的整行注释忽略。
void CollectAclEntries(const std::string& text,
                       std::vector<std::string>* entries) {
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t newline = text.find('\n', begin);
        const std::string line = TrimAclText(text.substr(
            begin, newline == std::string::npos ? std::string::npos
                                                : newline - begin));
        if (!line.empty() && line.front() != '#') {
            std::size_t start = 0;
            for (;;) {
                const std::size_t separator = line.find(';', start);
                const std::string piece = TrimAclText(line.substr(
                    start, separator == std::string::npos
                               ? std::string::npos
                               : separator - start));
                if (!piece.empty()) {
                    entries->push_back(piece);
                }
                if (separator == std::string::npos) {
                    break;
                }
                start = separator + 1;
            }
        }
        if (newline == std::string::npos) {
            break;
        }
        begin = newline + 1;
    }
}
}  // namespace

// ============================================================================
// C2 per-token ACL：规则匹配与配置解析
// ============================================================================

bool detail::TunnelAclCidr::Matches(const std::string& ip) const noexcept {
    if (family != AF_INET && family != AF_INET6) {
        return false;
    }
    // 双栈监听（public_host="::"）时 IPv4 对端会以 ::ffff:127.0.0.1 出现；
    // v4 规则必须能把这种映射地址当作 v4 来匹配（否则 CIDR 规则静默失效）。
    const std::string* target = &ip;
    std::string mapped;
    if (family == AF_INET && ip.size() > 7U &&
        ip.compare(0, 7, "::ffff:") == 0) {
        mapped = ip.substr(7);
        target = &mapped;
    }
    std::uint8_t address[16] = {};
    if (::inet_pton(family, target->c_str(), address) != 1) {
        return false;
    }
    const std::size_t full = static_cast<std::size_t>(bits) / 8U;
    const unsigned remainder = static_cast<unsigned>(bits) % 8U;
    if (std::memcmp(address, prefix, full) != 0) {
        return false;
    }
    if (remainder == 0U) {
        return true;
    }
    const std::uint8_t mask = static_cast<std::uint8_t>(0xFFU << (8U - remainder));
    return (address[full] & mask) == (prefix[full] & mask);
}

bool detail::TunnelAclTenant::AllowsIp(const std::string& ip) const noexcept {
    if (!acl_governed) {
        return true;  // 单 token 旧模式：ACL 关闭，保持原行为。
    }
    if (!HasRules()) {
        return default_allow;  // 无规则 = 默认拒绝（可显式放开）。
    }
    if (cidrs.empty()) {
        return true;  // 该维度未配置 = 不限制（K8s ipWhiteList 语义）。
    }
    for (const detail::TunnelAclCidr& rule : cidrs) {
        if (rule.Matches(ip)) {
            return true;
        }
    }
    return false;
}

bool detail::TunnelAclTenant::AllowsSubdomain(const std::string& subdomain,
                                      const std::string& base_domain) const {
    if (!acl_governed) {
        return true;
    }
    if (!HasRules()) {
        return default_allow;
    }
    if (domains.empty()) {
        return true;
    }
    const std::string short_name = ToLower(subdomain);
    std::string full_name = short_name;
    if (!base_domain.empty()) {
        full_name += ".";
        full_name += ToLower(base_domain);
    }
    for (const std::string& pattern : domains) {
        if (AclDomainPatternMatches(pattern, short_name) ||
            AclDomainPatternMatches(pattern, full_name)) {
            return true;
        }
    }
    return false;
}

bool TunnelServer::ParseAclText(
    const std::string& text,
    std::vector<std::shared_ptr<detail::TunnelAclTenant>>* tenants,
    std::string* error) {
    if (tenants == nullptr) {
        return false;
    }
    tenants->clear();
    std::vector<std::string> entries;
    CollectAclEntries(text, &entries);
    if (entries.empty()) {
        if (error != nullptr) {
            *error = "ACL is empty (no 'token=rule' entries)";
        }
        return false;
    }
    for (const std::string& entry : entries) {
        // 用**最后一个** '=' 分隔：规则值里不含 '='，而 base64 token 的 '='
        // 填充会被归到 token 一侧（token 仍不应包含 '='，见设计文档）。
        const std::size_t separator = entry.rfind('=');
        if (separator == std::string::npos) {
            if (error != nullptr) {
                *error = "ACL entry missing '=': '" + entry + "'";
            }
            return false;
        }
        const std::string token = TrimAclText(entry.substr(0, separator));
        const std::string rules_text = TrimAclText(entry.substr(separator + 1));
        if (token.empty()) {
            if (error != nullptr) {
                *error = "ACL entry has an empty token";
            }
            return false;
        }
        for (const std::shared_ptr<detail::TunnelAclTenant>& existing : *tenants) {
            if (existing->token == token) {
                if (error != nullptr) {
                    *error = "duplicate token in ACL (tenant rules must be "
                             "independent): '" +
                             token + "'";
                }
                return false;
            }
        }
        auto tenant = std::make_shared<detail::TunnelAclTenant>();
        tenant->token = token;
        tenant->psk = DerivePsk(token);
        tenant->acl_governed = true;
        tenant->default_allow = m_config.acl_default_allow;
        std::size_t start = 0;
        for (;;) {
            const std::size_t comma = rules_text.find(',', start);
            const std::string rule = TrimAclText(rules_text.substr(
                start, comma == std::string::npos ? std::string::npos
                                                  : comma - start));
            if (!rule.empty()) {
                const std::size_t colon = rule.find(':');
                if (colon == std::string::npos) {
                    if (error != nullptr) {
                        *error = "ACL rule needs 'cidr:' or 'domain:' prefix: '" +
                                 rule + "'";
                    }
                    return false;
                }
                const std::string kind =
                    ToLower(TrimAclText(rule.substr(0, colon)));
                const std::string value = TrimAclText(rule.substr(colon + 1));
                if (kind == "cidr") {
                    detail::TunnelAclCidr cidr;
                    if (!ParseAclCidr(value, &cidr)) {
                        if (error != nullptr) {
                            *error = "invalid CIDR '" + value + "' for token '" +
                                     token + "'";
                        }
                        return false;
                    }
                    tenant->cidrs.push_back(cidr);
                } else if (kind == "domain") {
                    const std::string pattern = ToLower(value);
                    if (!IsValidAclDomainPattern(pattern)) {
                        if (error != nullptr) {
                            *error = "invalid domain pattern '" + value +
                                     "' for token '" + token +
                                     "' (allowed: '*', '*.suffix' or exact)";
                        }
                        return false;
                    }
                    tenant->domains.push_back(pattern);
                } else {
                    if (error != nullptr) {
                        *error = "unknown ACL rule type '" + kind +
                                 "' (expected cidr/domain)";
                    }
                    return false;
                }
            }
            if (comma == std::string::npos) {
                break;
            }
            start = comma + 1;
        }
        tenants->push_back(std::move(tenant));
    }
    return true;
}

bool TunnelServer::LoadAclFile(const std::string& path, std::string* text,
                               std::string* error) {
    if (text == nullptr) {
        return false;
    }
    std::ifstream input(path.c_str(), std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "cannot open ACL file '" + path + "'";
        }
        return false;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size < 0 ||
        static_cast<std::uint64_t>(size) > kMaxAclFileBytes) {
        if (error != nullptr) {
            *error = "ACL file '" + path + "' is too large (limit 1 MiB)";
        }
        return false;
    }
    input.seekg(0, std::ios::beg);
    text->resize(static_cast<std::size_t>(size));
    if (size > 0) {
        input.read(&(*text)[0], size);
    }
    if (input.bad() ||
        static_cast<std::size_t>(input.gcount()) !=
            static_cast<std::size_t>(size)) {
        if (error != nullptr) {
            *error = "cannot read ACL file '" + path + "'";
        }
        return false;
    }
    // UTF-8 BOM（Windows 记事本常见）不参与解析。
    if (text->size() >= 3U &&
        static_cast<unsigned char>((*text)[0]) == 0xEFU &&
        static_cast<unsigned char>((*text)[1]) == 0xBBU &&
        static_cast<unsigned char>((*text)[2]) == 0xBFU) {
        text->erase(0, 3);
    }
    return true;
}

// ============================================================================
// TunnelServer
// ============================================================================

TunnelServer::TunnelServer(TunnelServerConfig config)
    : m_config(std::move(config)) {
    if (!m_config.token.empty() || !m_config.token_acl.empty() ||
        !m_config.acl_file.empty()) {
        m_auth_required = true;
    }
    // token/ACL 都为空时 Start() 直接失败；这里保持 auth_required() ==
    // false 的可见性（表示「配置缺失」，而不是「运行在无鉴权模式」）。
    // 可取消的停止信号：HandlePublic 里每个 RelayPipe 都挂在它下面，
    // Stop() 一次 cancel 就能让阻塞在 done_cv 上的 Run 返回。
    auto stop_signal = Context::WithCancel(Context::Background());
    m_stop_ctx = std::move(stop_signal.first);
    m_stop_cancel = std::move(stop_signal.second);
    InitMetrics();
}

TunnelServer::~TunnelServer() {
    Stop();
    // P0-1（高可用巡检）：Stop() 的 WaitWorkers 有 15 s 预算；超时返回时
    // detached worker 可能仍在 HandlePublic / HandleControl 的收尾路径上，
    // 或阻塞在用户事件回调（Emit）里，并且持有 `this`。此时若按常规析构
    // 释放成员/对象内存，worker 恢复后访问 m_* 即 use-after-free。
    //
    // 修复策略：把对象生命周期延长到 worker 真正退出——析构在这里阻塞等
    // `active == 0`，等待期间对象、全部成员与 m_workers 记账块都保持有效。
    // - 常规路径：Stop() 已 shutdown 所有连接并 cancel RelayPipe，worker 读
    //   到 EOF/ECANCELED 后退出，等待是有限的（与 Stop 的超时无关）；
    // - 病态路径：第三方回调永久阻塞时析构会一直等（进程退出由运维
    //   SIGKILL），但绝不会出现悬空指针/崩溃。这是有意的取舍：宁可退出
    //   变慢，也不释放仍被 worker 引用的对象。
    // 注意：这里只用日志（不 Emit），避免析构本身再次进入用户回调。
    const std::shared_ptr<WorkerRegistry> registry = m_workers;
    std::size_t active_workers = 0;
    {
        std::lock_guard<std::mutex> lock(registry->mutex);
        active_workers = registry->active;
    }
    if (active_workers > 0) {
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
            << "[tunnel] WARN destructor: " << active_workers
            << " worker(s) still running after Stop(); delaying object "
               "destruction until they exit (prevents use-after-free)";
        std::unique_lock<std::mutex> lock(registry->mutex);
        registry->cv.wait(lock, [&registry] { return registry->active == 0; });
    }
}

void TunnelServer::InitMetrics() {
    go2cpp::metrics::Registry& registry = go2cpp::metrics::Registry::Default();
    m_metric_connections = &registry.GetCounter(
        kMetricConnectionsName, kMetricConnectionsHelp);
    m_metric_streams = &registry.GetCounter(kMetricStreamsName,
                                            kMetricStreamsHelp);
    m_metric_auth_failures = &registry.GetCounter(
        kMetricAuthFailuresName, kMetricAuthFailuresHelp);
    m_metric_spawn_failures = &registry.GetCounter(
        kMetricSpawnFailuresName, kMetricSpawnFailuresHelp);
    m_metric_acl_denied = &registry.GetCounter(kMetricAclDeniedName,
                                               kMetricAclDeniedHelp);
    m_metric_streams_rejected = &registry.GetCounter(
        kMetricStreamsRejectedName, kMetricStreamsRejectedHelp);
    m_metric_bytes_in = &registry.GetCounter(kMetricBytesInName,
                                             kMetricBytesInHelp);
    m_metric_bytes_out = &registry.GetCounter(kMetricBytesOutName,
                                              kMetricBytesOutHelp);
    m_metric_online = &registry.GetGauge(kMetricOnlineName,
                                         kMetricOnlineHelp);
}

void TunnelServer::BeginDrain() {
    if (m_draining.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    std::vector<MuxSession::Ptr> sessions;
    {
        std::lock_guard<std::mutex> lock(m_tunnels_mutex);
        for (auto& item : m_tunnels) {
            item.second->draining.store(true, std::memory_order_release);
            if (item.second->session) {
                sessions.push_back(item.second->session);
            }
            std::lock_guard<std::mutex> entry_lock(item.second->mutex);
            for (const MuxSession::Ptr& data : item.second->data_sessions) {
                sessions.push_back(data);
            }
        }
    }
    for (const MuxSession::Ptr& session : sessions) {
        (void)session->SendGoAway(1, 0);
    }
    Emit("[tunnel] drain: 已发送 GOAWAY，等待 " +
         std::to_string(sessions.size()) + " 条会话的在途流排空");
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(
                              std::max(0, m_config.drain_timeout_ms));
    while (std::chrono::steady_clock::now() < deadline) {
        std::size_t active = 0;
        {
            std::lock_guard<std::mutex> lock(m_tunnels_mutex);
            for (auto& item : m_tunnels) {
                if (item.second->session) {
                    active += item.second->session->streams_active();
                }
                std::lock_guard<std::mutex> entry_lock(item.second->mutex);
                for (const MuxSession::Ptr& data : item.second->data_sessions) {
                    active += data->streams_active();
                }
            }
        }
        if (active == 0) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

MuxSession::Ptr TunnelServer::PickSession(
    const std::shared_ptr<Entry>& entry) {
    if (!entry) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    for (auto it = entry->data_sessions.begin();
         it != entry->data_sessions.end();) {
        if (!*it || !(*it)->alive()) {
            it = entry->data_sessions.erase(it);
        } else {
            ++it;
        }
    }
    if (entry->data_sessions.empty()) {
        return entry->session;
    }
    const std::size_t index =
        entry->round_robin.fetch_add(1, std::memory_order_relaxed) %
        entry->data_sessions.size();
    return entry->data_sessions[index];
}

std::int64_t TunnelServer::uptime_ms() const noexcept {
    const std::int64_t started = m_started_ms.load(std::memory_order_acquire);
    if (started <= 0) {
        return 0;
    }
    const std::int64_t now = NowMs();
    return now > started ? now - started : 0;
}

std::size_t TunnelServer::active_streams() const {
    // 与前缀路由同源：只统计已注册隧道。m_tunnels_mutex -> entry->mutex 的
    // 加锁顺序与 BeginDrain / Stop 一致，不会与注册路径形成环。
    std::size_t total = 0;
    std::lock_guard<std::mutex> lock(m_tunnels_mutex);
    for (const auto& item : m_tunnels) {
        const std::shared_ptr<Entry>& entry = item.second;
        if (!entry) {
            continue;
        }
        if (entry->session) {
            total += entry->session->streams_active();
        }
        {
            std::lock_guard<std::mutex> entry_lock(entry->mutex);
            for (const MuxSession::Ptr& data : entry->data_sessions) {
                if (data) {
                    total += data->streams_active();
                }
            }
        }
        total += entry->raw_active.load(std::memory_order_relaxed);
    }
    return total;
}

void TunnelServer::HandleInternal(const TcpConn::Ptr& conn,
                                  const std::string& method,
                                  const std::string& path,
                                  const std::string& token) {
    // 先鉴权再区分路径：未授权请求不应得知哪个内部端点存在。
    //
    // 默认安全（P2）：未配置 --metrics-token 时，内部端点只允许回环来源。
    // 旧行为是「空 token = 不鉴权」，任何能访问公网端口的人都能从
    // /__tunnel__/status 读到 local_target 与在线客户端的 peer IP。
    // 配置 token 后仍以 token 为准（便于非本机采集器带 header 拉取）。
    if (metrics_auth_required()) {
        if (!ConstantTimeEquals(token, m_config.metrics_token)) {
            SendResponse(conn, 401, "Unauthorized",
                         "text/plain; charset=utf-8",
                         "missing or invalid X-Tunnel-Metrics-Token\n");
            return;
        }
    } else {
        const std::string peer = conn ? conn->PeerText() : std::string();
        if (!IsLoopbackPeer(peer)) {
            Emit("[tunnel] internal endpoint denied: non-loopback peer '" +
                 (peer.empty() ? std::string("<unknown>") : peer) +
                 "' without --metrics-token");
            SendResponse(conn, 401, "Unauthorized",
                         "text/plain; charset=utf-8",
                         "internal endpoints require a loopback source when "
                         "--metrics-token is not set\n");
            return;
        }
    }
    // 只读端点：写方法一律拒绝，避免被误当成隧道转发入口。
    if (method != "GET" && method != "HEAD") {
        SendResponse(conn, 405, "Method Not Allowed",
                     "text/plain; charset=utf-8",
                     "internal endpoints only accept GET/HEAD\n");
        return;
    }
    if (path == kMetricsPath) {
        SendResponse(conn, 200, "OK",
                     "text/plain; version=0.0.4; charset=utf-8",
                     BuildMetricsText());
        return;
    }
    if (path == kStatusPath) {
        SendResponse(conn, 200, "OK", "application/json; charset=utf-8",
                     BuildStatusJson());
        return;
    }
    SendResponse(conn, 404, "Not Found", "text/plain; charset=utf-8",
                 "unknown internal endpoint " + path + "\n");
}

std::string TunnelServer::BuildMetricsText() const {
    std::string text;
    text.reserve(2048);
    const auto append = [&text](const char* name, const char* help,
                                const char* type, const std::string& value) {
        text += "# HELP ";
        text += name;
        text += ' ';
        text += help;
        text += "\n# TYPE ";
        text += name;
        text += ' ';
        text += type;
        text += '\n';
        text += name;
        text += ' ';
        text += value;
        text += '\n';
    };
    const auto number = [](std::uint64_t value) { return std::to_string(value); };

    // 任务要求的 5 项放最前；其余既有 tunnel 指标一并暴露，便于同一抓取点
    // 排障（都来自同一个 Registry / 同一把连接计数，不会出现两份口径）。
    append(kMetricSpawnFailuresName, kMetricSpawnFailuresHelp, "counter",
           number(CounterValue(m_metric_spawn_failures)));
    append(kMetricAuthFailuresName, kMetricAuthFailuresHelp, "counter",
           number(CounterValue(m_metric_auth_failures)));
    append(kMetricStreamsRejectedName, kMetricStreamsRejectedHelp, "counter",
           number(CounterValue(m_metric_streams_rejected)));
    append(kMetricAclDeniedName, kMetricAclDeniedHelp, "counter",
           number(CounterValue(m_metric_acl_denied)));
    append(kMetricActiveConnectionsName, kMetricActiveConnectionsHelp, "gauge",
           number(static_cast<std::uint64_t>(active_connections())));
    append(kMetricActiveStreamsName, kMetricActiveStreamsHelp, "gauge",
           number(static_cast<std::uint64_t>(active_streams())));
    append(kMetricConnectionsName, kMetricConnectionsHelp, "counter",
           number(m_connections_total.load(std::memory_order_relaxed)));
    append(kMetricStreamsName, kMetricStreamsHelp, "counter",
           number(CounterValue(m_metric_streams)));
    append(kMetricBytesInName, kMetricBytesInHelp, "counter",
           number(CounterValue(m_metric_bytes_in)));
    append(kMetricBytesOutName, kMetricBytesOutHelp, "counter",
           number(CounterValue(m_metric_bytes_out)));
    const double online =
        m_metric_online != nullptr ? m_metric_online->Value() : 0.0;
    append(kMetricOnlineName, kMetricOnlineHelp, "gauge",
           number(static_cast<std::uint64_t>(online)));
    return text;
}

std::string TunnelServer::BuildStatusJson() const {
    const std::int64_t uptime = uptime_ms();
    const std::size_t online = registration_count();
    const std::size_t connections_active = active_connections();
    const std::size_t streams_active = active_streams();
    const std::uint64_t connections_total =
        m_connections_total.load(std::memory_order_relaxed);

    std::string json = "{\"server\":\"go2cpp-tunnel\",\"version\":1,";
    // server_version 与 CMakeLists 的 project(... VERSION 0.1.0) 保持同步。
    json += "\"server_version\":\"0.1.0\",\"public_port\":";
    json += std::to_string(m_public_port);
    json += ",\"draining\":";
    json += draining() ? "true" : "false";
    json += ",\"uptime_ms\":";
    json += std::to_string(uptime);
    json += ",\"uptime_seconds\":";
    json += std::to_string(uptime / 1000);
    json += ",\"connections_total\":";
    json += std::to_string(connections_total);
    json += ",\"connections_active\":";
    json += std::to_string(connections_active);
    json += ",\"max_connections\":";
    json += std::to_string(m_config.max_connections);
    json += ",\"registrations\":";
    json += std::to_string(online);
    json += ",\"max_registrations\":";
    json += std::to_string(m_config.max_registrations);
    json += ",\"active\":{\"connections\":";
    json += std::to_string(connections_active);
    json += ",\"streams\":";
    json += std::to_string(streams_active);
    json += ",\"tunnels\":";
    json += std::to_string(online);
    json += "},\"limits\":{\"max_connections\":";
    json += std::to_string(m_config.max_connections);
    json += ",\"max_registrations\":";
    json += std::to_string(m_config.max_registrations);
    json += ",\"max_streams_per_tunnel\":";
    json += std::to_string(m_config.max_streams_per_tunnel);
    json += "},\"counters\":{\"connections_total\":";
    json += std::to_string(connections_total);
    json += ",\"streams_total\":";
    json += std::to_string(CounterValue(m_metric_streams));
    json += ",\"streams_rejected\":";
    json += std::to_string(CounterValue(m_metric_streams_rejected));
    json += ",\"auth_failures\":";
    json += std::to_string(CounterValue(m_metric_auth_failures));
    json += ",\"spawn_failures\":";
    json += std::to_string(CounterValue(m_metric_spawn_failures));
    json += ",\"bytes_in\":";
    json += std::to_string(CounterValue(m_metric_bytes_in));
    json += ",\"bytes_out\":";
    json += std::to_string(CounterValue(m_metric_bytes_out));
    json += "},\"tunnels\":[";
    const std::vector<TunnelSnapshot> list = tunnels();
    for (std::size_t index = 0; index < list.size(); ++index) {
        if (index != 0) {
            json += ',';
        }
        const TunnelSnapshot& item = list[index];
        json += "{\"subdomain\":\"" + JsonEscape(item.subdomain) + "\",";
        json += "\"url\":\"" + JsonEscape(item.public_url) + "\",";
        json += "\"peer\":\"" + JsonEscape(item.peer) + "\",";
        json += "\"local\":\"" + JsonEscape(item.local_target) + "\",";
        json += "\"streams\":" + std::to_string(item.streams_active) + ",";
        json += "\"streams_total\":" + std::to_string(item.streams_total) + ",";
        json += "\"data_connections\":" +
                std::to_string(item.data_connections) + ",";
        json += "\"bytes_in\":" + std::to_string(item.bytes_in) + ",";
        json += "\"bytes_out\":" + std::to_string(item.bytes_out) + ",";
        json += "\"online_ms\":" + std::to_string(item.online_ms) + ",";
        json += "\"draining\":";
        json += item.draining ? "true" : "false";
        json += '}';
    }
    json += "]}";
    return json;
}

std::string TunnelServer::DetectLocalAddress() {
    // UDP socket 的 connect 只选路、不发包；离线时失败，回落到回环。
    //
    // 句柄类型必须是 SocketHandle 而不是 int：Windows 的 SOCKET 是 uintptr_t，
    // 用 int 接会截断，且「< 0」对 INVALID_SOCKET(0xFFFF...) 判断错误。
    const SocketHandle fd = platform::CreateSocket(AF_INET, SOCK_DGRAM, 0);
    if (!IsValidSocket(fd)) {
        return "127.0.0.1";
    }
    sockaddr_in remote{};
    remote.sin_family = AF_INET;
    remote.sin_port = htons(53);
    ::inet_pton(AF_INET, "8.8.8.8", &remote.sin_addr);
    std::string result = "127.0.0.1";
    if (::connect(ToNative(fd), reinterpret_cast<const sockaddr*>(&remote),
                  sizeof(remote)) == 0) {
        sockaddr_in local{};
        socklen_t length = sizeof(local);
        if (::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(&local),
                          &length) == 0) {
            char text[INET_ADDRSTRLEN] = {};
            if (::inet_ntop(AF_INET, &local.sin_addr, text, sizeof(text)) !=
                nullptr) {
                result = text;
            }
        }
    }
    platform::CloseSocket(fd);
    return result;
}

bool TunnelServer::Start(ErrorPtr* err) {
    // 鉴权配置在 listen 之前完成：配置错误不会先占端口再失败。
    // 两种模式互斥且都必须「失败关闭」：
    //   1) 旧单 token：--token 必填（空 token 曾等于无鉴权）；
    //   2) C2 per-token ACL：租户与规则来自 --token-acl/--acl-file；若同时
    //      给了 --token，它必须在 ACL 中列出（不做隐式管理员旁路）。
    //
    // 先解析到局部变量，**不碰**运行中的 m_tenants：对已启动实例再次
    // Start() 时认证线程仍可能读 m_tenants，提前 clear 是数据竞争。
    std::vector<std::shared_ptr<detail::TunnelAclTenant>> parsed_tenants;
    const bool acl_enabled =
        !m_config.token_acl.empty() || !m_config.acl_file.empty();
    if (!m_config.token_acl.empty() && !m_config.acl_file.empty()) {
        if (err != nullptr) {
            *err = NewError(
                "tunnel: --token-acl and --acl-file are mutually exclusive");
        }
        return false;
    }
    if (acl_enabled) {
        std::string acl_text;
        if (!m_config.acl_file.empty()) {
            std::string read_error;
            if (!LoadAclFile(m_config.acl_file, &acl_text, &read_error)) {
                if (err != nullptr) {
                    *err = NewError("tunnel: " + read_error);
                }
                return false;
            }
        } else {
            acl_text = m_config.token_acl;
        }
        std::string parse_error;
        if (!ParseAclText(acl_text, &parsed_tenants, &parse_error)) {
            if (err != nullptr) {
                *err = NewError("tunnel: " + parse_error);
            }
            return false;
        }
        if (!m_config.token.empty()) {
            bool listed = false;
            for (const std::shared_ptr<detail::TunnelAclTenant>& tenant :
                 parsed_tenants) {
                if (ConstantTimeEquals(tenant->token, m_config.token)) {
                    listed = true;
                }
            }
            if (!listed) {
                if (err != nullptr) {
                    *err = NewError(
                        "tunnel: --token is not listed in the ACL; add it to "
                        "the ACL file (or remove --token) so every credential "
                        "has explicit rules");
                }
                return false;
            }
        }
    } else {
        if (m_config.token.empty()) {
            if (err != nullptr) {
                *err = NewError(
                    "tunnel: --token is required (an empty token would let any "
                    "client register any subdomain)");
            }
            return false;
        }
        // 单 token 旧模式：构造一条不受 ACL 约束的 synthetic 租户，使认证
        // 路径只有一条（不再保留 m_psk 旁路）。
        auto tenant = std::make_shared<detail::TunnelAclTenant>();
        tenant->token = m_config.token;
        tenant->psk = DerivePsk(m_config.token);
        tenant->acl_governed = false;
        tenant->default_allow = true;
        parsed_tenants.push_back(std::move(tenant));
    }
    if (m_running.exchange(true)) {
        if (err != nullptr) {
            *err = NewError("tunnel: server already started");
        }
        return false;
    }
    // 竞态窗口已过（未启动前没有 worker），此时才发布租户表。
    m_acl_enabled = acl_enabled;
    m_auth_required = !parsed_tenants.empty();
    m_tenants = std::move(parsed_tenants);
    // 重启复位（A4 P1）：Stop() 把 stopping/draining 置为终止态并 cancel
    // m_stop_ctx，且都不会被改回——直接复用实例会让 Spawn 退化为在 accept
    // 线程内同步执行（首个 worker 阻塞整个 accept 循环）、RelayPipe 立即取消、
    // status() 永久 draining。
    m_draining.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_workers->mutex);
        m_workers->stopping = false;
    }
    {
        auto stop_signal = Context::WithCancel(Context::Background());
        m_stop_ctx = std::move(stop_signal.first);
        m_stop_cancel = std::move(stop_signal.second);
    }
    m_display_host = m_config.display_host.empty()
                         ? DetectLocalAddress()
                         : m_config.display_host;

    std::string listen_error;
    m_control_listener = TcpListener::Listen(
        m_config.control_host, m_config.control_port, &listen_error);
    if (!m_control_listener) {
        if (err != nullptr) {
            *err = NewError("tunnel: control listen: " + listen_error);
        }
        m_running.store(false);
        return false;
    }
    m_public_listener = TcpListener::Listen(
        m_config.public_host, m_config.public_port, &listen_error);
    if (!m_public_listener) {
        if (err != nullptr) {
            *err = NewError("tunnel: public listen: " + listen_error);
        }
        m_control_listener->Close();
        m_control_listener.reset();
        m_running.store(false);
        return false;
    }
    m_control_port = m_control_listener->BoundPort();
    m_public_port = m_public_listener->BoundPort();
    // 公网 TLS 与 net.cpp 的 `ServerTlsForPort(m_port)` 同源：Accept 已在
    // 端口匹配时完成握手，这里把同一判定同步给对外语义（https URL 与
    // X-Forwarded-Proto），避免「链路已加密、后端仍以为在 http」。
    m_public_tls = PublicPortTlsFromEnv(m_public_port);

    // T-04：数据面协程运行时。TLS 下保持线程模式（fd 上是密文，SSL_read 的
    // 等待不能绕开 TLS 解密）。Windows 与 POSIX 同构：CoroutineRuntime 的
    // Windows 后端用项目已有的 detail::MakeContext/JumpContext
    // （CreateFiber/SwitchToFiber），不再退化为每连接一线程。
    m_fiber_mode = false;
    if (!TlsEnabledFromEnv()) {
        m_fiber_runtime.reset(new (std::nothrow) detail::FiberRuntime());
#if defined(_WIN32)
        // Windows 的 CreateFiber 由 context_backend 统一抬高预留（8 MiB），
        // 这里的 stack_bytes 只是提交语义的提示；沿用试点验证过的 64 KiB。
        constexpr std::size_t kFiberStackBytes = 64U * 1024U;
#else
        constexpr std::size_t kFiberStackBytes = 32U * 1024U;
#endif
        if (m_fiber_runtime &&
            m_fiber_runtime->Start(4, kFiberStackBytes)) {
            m_fiber_mode = true;
        } else {
            m_fiber_runtime.reset();
        }
    }

    // T-03 同类：启动期线程创建失败不能把 std::system_error 抛给调用方
    // T-03 同类：启动期线程创建失败不能把 std::system_error 抛给调用方
    // （server_main 未捕获 → std::terminate）。统一转成 Start 的 false + err，
    // 并停掉已启动的部分（Stop() 会 join 已起的 accept 线程、关闭监听）。
    try {
        m_control_thread = std::thread([this] { ControlAcceptLoop(); });
    } catch (const std::system_error& error) {
        if (err != nullptr) {
            *err = NewError("tunnel: control accept thread: " +
                            std::string(error.what()) +
                            " (errno=" +
                            std::to_string(error.code().value()) + ")");
        }
        Stop();
        return false;
    }
    try {
        m_public_thread = std::thread([this] { PublicAcceptLoop(); });
    } catch (const std::system_error& error) {
        if (err != nullptr) {
            *err = NewError("tunnel: public accept thread: " +
                            std::string(error.what()) +
                            " (errno=" +
                            std::to_string(error.code().value()) + ")");
        }
        Stop();
        return false;
    } catch (...) {
        if (err != nullptr) {
            *err = NewError("tunnel: public accept thread: unknown error");
        }
        Stop();
        return false;
    }
    // 监听与 accept 线程都已就绪：uptime 从此处起算（重启会刷新）。
    m_started_ms.store(NowMs(), std::memory_order_release);
    return true;
}

void TunnelServer::Stop() {
    if (!m_running.exchange(false)) {
        return;
    }
    if (m_control_listener) {
        m_control_listener->Close();
    }
    if (m_public_listener) {
        m_public_listener->Close();
    }
    if (m_control_thread.joinable()) {
        m_control_thread.join();
    }
    if (m_public_thread.joinable()) {
        m_public_thread.join();
    }
    // 优雅关闭：先发 GOAWAY 并等在途流排空，再强制断开。
    BeginDrain();
    std::vector<MuxSession::Ptr> sessions;
    {
        std::lock_guard<std::mutex> lock(m_tunnels_mutex);
        for (auto& entry : m_tunnels) {
            if (entry.second->session) {
                sessions.push_back(entry.second->session);
            }
            std::lock_guard<std::mutex> entry_lock(entry.second->mutex);
            for (const MuxSession::Ptr& data : entry.second->data_sessions) {
                sessions.push_back(data);
            }
            entry.second->data_sessions.clear();
        }
        m_tunnels.clear();
    }
    for (const MuxSession::Ptr& session : sessions) {
        session->Stop();
    }
    if (m_metric_online != nullptr) {
        m_metric_online->Set(0);
    }
    m_control_listener.reset();
    m_public_listener.reset();
    // 强制阶段第一步：取消在途公网请求 + 打断阻塞读。
    // - 先 cancel：RelayPipe::Run 挂在 m_stop_ctx 下，done_cv 立即醒来并
    //   ForceCloseAll，两端的 Direction 线程才有机会 join；
    // - 再 Shutdown：卡在 ReadHttpHead / Read 上的 worker 只有
    //   shutdown(SHUT_RDWR) 才能返回（TcpConn::Shutdown 幂等、任意线程可调）；
    // - 必须在 WaitWorkers 之前，否则等的是一个还在阻塞的 worker。
    if (m_stop_cancel) {
        m_stop_cancel();
    }
    {
        std::vector<TcpConn::Ptr> inflight;
        {
            std::lock_guard<std::mutex> lock(m_inflight_mutex);
            inflight.reserve(m_inflight_public.size());
            for (const auto& item : m_inflight_public) {
                inflight.push_back(item.second);
            }
        }
        // 锁外 shutdown：shutdown 是系统调用，持锁时可能挡住 HandlePublic
        // 的注销路径（注销要拿同一把锁）。
        for (const TcpConn::Ptr& conn : inflight) {
            conn->Shutdown();
        }
    }
    // 握手中的控制连接同样要 shutdown：否则每条半开连接都会把 Stop() 拖到
    // 10 s 帧读超时（20 条并发时 WaitWorkers 只剩 5 s 余量）。此时 accept
    // 线程已 join，不会有新连接插入这张表。
    {
        std::vector<TcpConn::Ptr> handshakes;
        {
            std::lock_guard<std::mutex> lock(m_handshake_mutex);
            handshakes.reserve(m_inflight_handshake.size());
            for (const auto& item : m_inflight_handshake) {
                handshakes.push_back(item.second);
            }
        }
        for (const TcpConn::Ptr& conn : handshakes) {
            conn->Shutdown();
        }
    }
    // 先置 stopping 再等待：与 Spawn() 的判定同锁，保证此后不会再有新的
    // detached 线程被创建（否则它会在 WaitWorkers 之后才登记，永远等不到）。
    {
        std::lock_guard<std::mutex> lock(m_workers->mutex);
        m_workers->stopping = true;
    }
    m_workers->cv.notify_all();
    // P0-1（高可用巡检）：超时绝不能静默丢弃——detached worker 仍持有
    // `this`（HandlePublic/HandleControl 的收尾与事件回调），Stop 返回后
    // 调用方一旦析构对象，worker 醒来访问 m_* 就是 use-after-free。
    // 这里记录「还有多少个 worker 没退出」；真正的生命周期保护在
    // `~TunnelServer()`：析构会等到 active 归零才销毁对象（见该函数注释）。
    constexpr int kStopWorkersBudgetMs = kHeadTimeoutMs + 5000;
    if (!WaitWorkers(kStopWorkersBudgetMs)) {
        std::size_t active_workers = 0;
        {
            std::lock_guard<std::mutex> lock(m_workers->mutex);
            active_workers = m_workers->active;
        }
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "[tunnel] ERROR stop timeout: " << active_workers
            << " worker(s) still running after " << kStopWorkersBudgetMs
            << " ms; connections were force-closed. Object destruction will "
               "block until every worker exits, so no worker can observe a "
               "destroyed TunnelServer (use-after-free eliminated).";
    }
    // T-04：协程运行时最后停：上面已 shutdown 所有在途连接，协程读到 EOF /
    // ECANCELED 后自行退出；Stop() 再等协程收尾并 join worker 线程。
    if (m_fiber_runtime) {
        m_fiber_runtime->Stop();
        m_fiber_runtime.reset();
    }
    m_fiber_mode = false;
    Emit("server stopped");
}

void TunnelServer::TrackInflight(const TcpConn::Ptr& conn) {
    if (!conn) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_inflight_mutex);
    m_inflight_public[conn.get()] = conn;
}

void TunnelServer::UntrackInflight(TcpConn* conn) {
    std::lock_guard<std::mutex> lock(m_inflight_mutex);
    m_inflight_public.erase(conn);
}

void TunnelServer::TrackHandshake(const TcpConn::Ptr& conn) {
    if (!conn) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_handshake_mutex);
    m_inflight_handshake[conn.get()] = conn;
}

void TunnelServer::UntrackHandshake(TcpConn* conn) {
    std::lock_guard<std::mutex> lock(m_handshake_mutex);
    m_inflight_handshake.erase(conn);
}

namespace {

/// accept 失败日志的限频状态（EMFILE 下每毫秒都可能失败，不能每次都打日志）。
struct AcceptErrorLogState {
    std::chrono::steady_clock::time_point last_log{};
};

/// 是否是「监听 fd 仍可读、accept 却立刻失败」的资源耗尽错误。
///
/// @details 用平台原始错误码判断：Windows 的 `WSAEMFILE(10024)` /
///          `WSAENOBUFS(10055)` 不在 `WsaToErrno` 的关键映射里，先归一
///          反而识别不出来。
bool IsAcceptResourceExhausted(int platform_error) {
#if defined(_WIN32)
    return platform_error == WSAEMFILE || platform_error == WSAENOBUFS;
#else
    return platform_error == EMFILE || platform_error == ENFILE ||
           platform_error == ENOBUFS;
#endif
}

/// 连续失败时的指数退避：1 → 2 → 4 → … → 100 ms（封顶）。
int AcceptBackoffMs(int consecutive) {
    int shift = consecutive - 1;
    if (shift < 0) {
        shift = 0;
    }
    if (shift > 7) {
        shift = 7;
    }
    const int delay = 1 << shift;
    return delay > 100 ? 100 : delay;
}

/**
 * @brief 处理一次 accept 空返回：正常超时返回 0；资源耗尽退避并记 ERROR。
 *
 * @param listener_name [in] "control" / "public"（日志区分监听端口）。
 * @param consecutive   [in,out] 连续资源错误数（成功 accept 后由调用方清零）。
 * @param state         [in,out] ERROR 日志限频状态。
 * @return 需要睡眠的毫秒数；0 表示这是正常轮询超时，不睡眠。
 *
 * ## 定位
 * 巡检 P0-3：`accept()` 返回空即 `continue` 在 EMFILE/ENFILE/ENOBUFS 下是
 * **忙等**——监听 fd 仍处于可读状态，poll 立即返回就绪、accept 立即失败，
 * 循环把 CPU 烧到 100% 且没有任何日志。这里按平台错误码分类：
 * - 非资源错误（poll 超时 / EINTR / 监听已关闭）：返回 0，正常回循环；
 * - 资源耗尽：Prometheus 计数 `go2cpp_tunnel_accept_errors_total` 每次 +1，
 *   ERROR 日志 1 s 限频（含连续次数与退避），并返回 1–100 ms 指数退避。
 *
 * ## 并发/失败语义
 * 只在 accept 线程调用；不抛异常；退避期间 Stop() 最多多等 100 ms。
 */
int HandleAcceptFailure(const char* listener_name, int* consecutive,
                        AcceptErrorLogState* state) {
    const int platform_error = platform::LastSocketErrorCode();
    if (!IsAcceptResourceExhausted(platform_error)) {
        *consecutive = 0;
        return 0;
    }
    ++(*consecutive);
    const int delay = AcceptBackoffMs(*consecutive);
    auto& counter = go2cpp::metrics::Registry::Default().GetCounter(
        "go2cpp_tunnel_accept_errors_total",
        "accept() resource-exhaustion failures on tunnel listeners "
        "(EMFILE/ENFILE/ENOBUFS)");
    counter.Inc();
    const auto now = std::chrono::steady_clock::now();
    if (state->last_log == std::chrono::steady_clock::time_point{} ||
        now - state->last_log >= std::chrono::seconds(1)) {
        state->last_log = now;
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "[tunnel] ERROR accept failed on " << listener_name
            << " listener: platform_error=" << platform_error
            << " (EMFILE/ENFILE/ENOBUFS: descriptor or buffer exhausted); "
               "backing off "
            << delay << " ms, consecutive=" << *consecutive
            << ". New connections are refused until resources free up.";
    }
    return delay;
}

}  // namespace

void TunnelServer::ControlAcceptLoop() {
    int consecutive_accept_errors = 0;
    AcceptErrorLogState accept_log_state;
    while (m_running.load(std::memory_order_acquire)) {
        // 清掉上一次的错误码：poll 超时不会写 errno，不清零会把上次的
        // EMFILE 残留误判成本次失败。
#if defined(_WIN32)
        ::WSASetLastError(0);
#else
        errno = 0;
#endif
        TcpConn::Ptr conn =
            m_control_listener->Accept(std::max(50, m_config.accept_timeout_ms));
        if (!conn) {
            const int backoff_ms = HandleAcceptFailure(
                "control", &consecutive_accept_errors, &accept_log_state);
            if (backoff_ms > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(backoff_ms));
            }
            continue;
        }
        consecutive_accept_errors = 0;
        // 准入在 accept 线程完成：超限连接不 Spawn，避免 detached 线程爆炸。
        std::shared_ptr<ConnectionLease> lease = TryReserveConnection();
        if (!lease) {
            Emit("[tunnel] connection rejected: max_connections (" +
                 std::to_string(m_config.max_connections) + ") reached");
            conn->Shutdown();
            continue;
        }
        if (!Spawn([this, conn, lease] {
                (void)lease;  // 租约只负责在 worker 结束时归还名额
                HandleControl(conn);
            })) {
            // T-03：线程创建失败不能静默丢连接。控制端口没有 HTTP 语义，
            // 无法回 503，只能立即关闭；ERROR 日志与指标已在 Spawn 内记录。
            Emit("[tunnel] control connection rejected: worker spawn failed");
            conn->Shutdown();
        }
    }
}

void TunnelServer::PublicAcceptLoop() {
    int consecutive_accept_errors = 0;
    AcceptErrorLogState accept_log_state;
    while (m_running.load(std::memory_order_acquire)) {
        // 与 ControlAcceptLoop 同源：清错误码后再 accept，避免旧 EMFILE
        // 残留被误判成本次失败（poll 超时不会写 errno）。
#if defined(_WIN32)
        ::WSASetLastError(0);
#else
        errno = 0;
#endif
        TcpConn::Ptr conn =
            m_public_listener->Accept(std::max(50, m_config.accept_timeout_ms));
        if (!conn) {
            const int backoff_ms = HandleAcceptFailure(
                "public", &consecutive_accept_errors, &accept_log_state);
            if (backoff_ms > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(backoff_ms));
            }
            continue;
        }
        consecutive_accept_errors = 0;
        // 准入在 accept 线程完成：超限连接直接 503，不 Spawn 线程。
        std::shared_ptr<ConnectionLease> lease = TryReserveConnection();
        if (!lease) {
            Emit("[tunnel] connection rejected: max_connections (" +
                 std::to_string(m_config.max_connections) +
                 ") reached (public 503)");
            SendResponse(conn, 503, "Service Unavailable",
                         "text/plain; charset=utf-8",
                         "server connection limit reached\n");
            continue;
        }
        // T-04：协程模式把连接交给固定数量的 worker（不再每连接一线程）；
        // 线程模式（TLS / Windows / 运行时启动失败）保持原语义。
        bool dispatched = false;
        // T-03 的可观测语义在协程模式下保留：进程建不出线程时用 503 拒绝，
        // 并递增 spawn_failures / 打事件日志，而不是把失败静默成半开连接。
        if (m_fiber_mode && !ThreadCreationAvailable()) {
            if (m_metric_spawn_failures != nullptr) {
                m_metric_spawn_failures->Inc();
            }
            Emit("[tunnel] public connection rejected: worker spawn failed (503)");
            SendResponse(conn, 503, "Service Unavailable",
                         "text/plain; charset=utf-8",
                         "server worker unavailable (thread spawn failed)\n");
            continue;
        }
        if (m_fiber_mode && m_fiber_runtime) {
            dispatched = m_fiber_runtime->Spawn([this, conn, lease] {
                (void)lease;  // 租约只负责在协程结束时归还名额
                HandlePublic(conn);
            });
        }
        if (!dispatched && !m_fiber_mode) {
            // T-03：先确认工作线程真的起来，再计「已接受连接」。Spawn 失败
            // 时回 503 并关闭，不把失败连接算成成功（成功路径语义不变）。
            dispatched = Spawn([this, conn, lease] {
                (void)lease;  // 租约只负责在 worker 结束时归还名额
                HandlePublic(conn);
            });
        }
        if (!dispatched) {
            Emit("[tunnel] public connection rejected: worker spawn failed (503)");
            SendResponse(conn, 503, "Service Unavailable",
                         "text/plain; charset=utf-8",
                         "server worker unavailable (thread spawn failed)\n");
            continue;
        }
        m_connections_total.fetch_add(1, std::memory_order_relaxed);
        if (m_metric_connections != nullptr) {
            m_metric_connections->Inc();
        }
    }
}

std::shared_ptr<const detail::TunnelAclTenant> TunnelServer::AuthenticateTenant(
    const std::uint8_t* challenge, const std::uint8_t* tag) const {
    std::shared_ptr<const detail::TunnelAclTenant> matched;
    // 遍历全部租户、不提前 break：提前返回会让「第几个 token」通过握手
    // 耗时泄露给未认证对端。命中后仍继续算完其余 PSK（常数级开销）。
    for (const std::shared_ptr<detail::TunnelAclTenant>& candidate : m_tenants) {
        if (!candidate) {
            continue;
        }
        if (VerifyAuthTag(candidate->psk, challenge, tag) && !matched) {
            matched = candidate;
        }
    }
    return matched;
}

void TunnelServer::HandleControl(TcpConn::Ptr conn) {
    // 握手中的连接必须登记：Stop() 靠它 shutdown，否则每个 worker 都要等
    // FrameReader::Next(10000) 的 10 s 读超时（half-control 实测现场）。
    struct HandshakeGuard {
        TunnelServer* server;
        TcpConn* conn;
        ~HandshakeGuard() { server->UntrackHandshake(conn); }
    } handshake_guard{this, conn.get()};
    TrackHandshake(conn);
    FrameReader reader(conn, m_config.with_checksum);
    frame::Frame frame;
    std::string error;

    // 0) 鉴权协商：token 必填（Start() 已拒绝空 token；这里防御性兜底）。
    //    没有 token 就没有挑战密钥——直接拒绝，绝不发「全零挑战」把校验
    //    降级成「人人可注册」（P0「默认 token 为空」）。
    if (!m_auth_required) {
        if (m_metric_auth_failures != nullptr) {
            m_metric_auth_failures->Inc();
        }
        Emit("control handshake failed: server token not configured");
        conn->Shutdown();
        return;
    }
    std::vector<std::uint8_t> challenge = MakeChallenge();
    if (challenge.size() != kChallengeBytes) {
        Emit("control handshake failed: CSPRNG unavailable");
        conn->Shutdown();
        return;
    }
    if (!WriteFrame(conn, m_config.with_checksum, FrameType::kChallenge,
                    challenge)) {
        Emit("control handshake failed: cannot send challenge");
        conn->Shutdown();
        return;
    }
    if (!reader.Next(10000, &frame, &error)) {
        Emit("control handshake failed: " + error);
        conn->Shutdown();
        return;
    }
    // 认证结果：命中的租户（C2 起一个服务端可持有多个 token，各自 ACL）。
    std::shared_ptr<const detail::TunnelAclTenant> tenant;
    {
        std::uint8_t tag[kAuthTagBytes] = {};
        const bool well_formed =
            static_cast<FrameType>(frame.type) == FrameType::kAuth &&
            DecodeAuth(frame.payload.data(), frame.payload.size(), tag);
        // 始终校验：没有「配置了 token 才校验」的旁路。
        if (well_formed) {
            tenant = AuthenticateTenant(challenge.data(), tag);
        }
        if (!tenant) {
            if (m_metric_auth_failures != nullptr) {
                m_metric_auth_failures->Inc();
            }
            HelloAck ack;
            ack.status = Status::kUnauthorized;
            ack.message = "invalid token";
            std::vector<std::uint8_t> payload;
            if (EncodeHelloAck(ack, &payload, nullptr)) {
                (void)WriteFrame(conn, m_config.with_checksum,
                                 FrameType::kHelloAck, payload);
            }
            Emit("control handshake failed: unauthorized");
            GracefulRejectClose(conn);
            return;
        }
    }

    // 1) 同步读 HELLO：客户端在收到 ACK 之前不会再发别的帧，读第一帧安全。
    if (!reader.Next(10000, &frame, &error)) {
        Emit("control handshake failed: " + error);
        conn->Shutdown();
        return;
    }
    if (static_cast<FrameType>(frame.type) != FrameType::kHello) {
        Emit("control handshake failed: first frame is not HELLO");
        conn->Shutdown();
        return;
    }
    Hello hello;
    if (!DecodeHello(frame.payload.data(), frame.payload.size(), &hello,
                     nullptr)) {
        Emit("control handshake failed: malformed HELLO");
        conn->Shutdown();
        return;
    }

    // 2) 版本 / 子域名校验（token 已在上一步用 PSK 验证，不再比对明文）。
    HelloAck ack;
    std::string subdomain = hello.subdomain;
    if (hello.version != kProtocolVersion) {
        ack.status = Status::kBadVersion;
        ack.message = "protocol version " + std::to_string(hello.version) +
                      " != " + std::to_string(kProtocolVersion);
    } else if (!subdomain.empty() && IsReservedSubdomain(subdomain)) {
        ack.status = Status::kRejected;
        ack.message = "reserved subdomain";
    } else if (!subdomain.empty() && !IsValidSubdomain(subdomain)) {
        ack.status = Status::kRejected;
        ack.message = "invalid subdomain";
    }
    if (ack.status != Status::kOk) {
        ack.subdomain = subdomain;
        std::vector<std::uint8_t> payload;
        if (EncodeHelloAck(ack, &payload, nullptr)) {
            (void)WriteFrame(conn, m_config.with_checksum, FrameType::kHelloAck,
                             payload);
        }
        Emit("tunnel rejected (" + std::string(StatusName(ack.status)) + "): " +
             subdomain + " " + ack.message);
        GracefulRejectClose(conn);
        return;
    }
    const bool is_data_connection =
        (hello.flags & kHelloFlagDataConnection) != 0;
    const std::string peer_ip = PeerAddressOnly(conn->PeerText());
    // 2b) C2 per-token ACL：来源 IP 对控制连接与数据连接都生效；子域允许
    //     列表只约束控制连接（数据连接绑定的是已注册子域）。默认拒绝：
    //     无任何规则的租户在这里被挡下，除非显式 --acl-default-allow。
    const bool acl_checks = m_acl_enabled && tenant->acl_governed;
    if (acl_checks && !tenant->AllowsIp(peer_ip)) {
        if (m_metric_acl_denied != nullptr) {
            m_metric_acl_denied->Inc();
        }
        HelloAck rejected;
        rejected.status = Status::kRejected;
        rejected.subdomain = subdomain;
        rejected.message = "ACL: source address " + peer_ip +
                           " is not allowed for this token";
        std::vector<std::uint8_t> payload;
        if (EncodeHelloAck(rejected, &payload, nullptr)) {
            (void)WriteFrame(conn, m_config.with_checksum,
                             FrameType::kHelloAck, payload);
        }
        Emit("tunnel rejected (ACL): " + subdomain + " " + rejected.message);
        GracefulRejectClose(conn);
        return;
    }
    if (subdomain.empty()) {
        for (int attempt = 0; attempt < 8 && subdomain.empty(); ++attempt) {
            const std::string candidate = MakeRandomSubdomain(6);
            if (Lookup(candidate)) {
                continue;
            }
            if (acl_checks &&
                !tenant->AllowsSubdomain(candidate, m_config.domain)) {
                continue;
            }
            subdomain = candidate;
        }
        if (subdomain.empty()) {
            ack.status = Status::kRejected;
            ack.subdomain = subdomain;
            ack.message = acl_checks ? "cannot allocate ACL-allowed subdomain"
                                     : "cannot allocate subdomain";
            std::vector<std::uint8_t> payload;
            if (EncodeHelloAck(ack, &payload, nullptr)) {
                (void)WriteFrame(conn, m_config.with_checksum,
                                 FrameType::kHelloAck, payload);
            }
            Emit("tunnel rejected: " + ack.message);
            GracefulRejectClose(conn);
            return;
        }
    }
    if (acl_checks && !is_data_connection &&
        !tenant->AllowsSubdomain(subdomain, m_config.domain)) {
        if (m_metric_acl_denied != nullptr) {
            m_metric_acl_denied->Inc();
        }
        HelloAck rejected;
        rejected.status = Status::kRejected;
        rejected.subdomain = subdomain;
        rejected.message =
            "ACL: subdomain '" + subdomain + "' is not allowed for this token";
        std::vector<std::uint8_t> payload;
        if (EncodeHelloAck(rejected, &payload, nullptr)) {
            (void)WriteFrame(conn, m_config.with_checksum,
                             FrameType::kHelloAck, payload);
        }
        Emit("tunnel rejected (ACL): " + subdomain + " " + rejected.message);
        GracefulRejectClose(conn);
        return;
    }

    // 3) 建会话。数据连接（frp work conn / rathole data channel 的等价物）
    //    只承载流，不注册隧道；控制连接负责注册与心跳。
    MuxConfig mux_config;
    mux_config.recv_queue_cap = m_config.recv_queue_cap;
    mux_config.idle_timeout_ms = m_config.idle_timeout_ms;
    mux_config.ping_interval_ms = m_config.ping_interval_ms;
    mux_config.with_checksum = m_config.with_checksum;
    MuxSession::Ptr session = MuxSession::Create(conn, mux_config);
    if (!session) {
        conn->Shutdown();
        return;
    }
    const std::string local_target =
        "127.0.0.1:" + std::to_string(hello.local_port);

    if (is_data_connection) {
        std::shared_ptr<Entry> entry = Lookup(subdomain);
        if (!entry || !entry->session || !entry->session->alive()) {
            ack.status = Status::kRejected;
            ack.subdomain = subdomain;
            ack.message = "unknown tunnel for data connection";
            std::vector<std::uint8_t> payload;
            if (EncodeHelloAck(ack, &payload, nullptr)) {
                (void)WriteFrame(conn, m_config.with_checksum,
                                 FrameType::kHelloAck, payload);
            }
            Emit("data connection rejected: unknown tunnel " + subdomain);
            session->Stop();
            return;
        }
        // 会话身份校验：数据连接必须回传注册时派生的 session id
        // （token + 子域）。只凭子域名时，任何知道子域的人都能挂数据连接
        // 截获别人的流量（P0「子域顶替」的配套校验）。
        const bool session_bound =
            !entry->session_id.empty() &&
            ConstantTimeEquals(hello.token, entry->session_id);
        // 兼容期旁路只认**该隧道归属租户**的明文 token（C2 多租户下
        // 不能拿任意合法 token 去挂别人的数据连接）。
        const bool legacy_token =
            !session_bound && !hello.token.empty() && entry->tenant &&
            ConstantTimeEquals(hello.token, entry->tenant->token);
        if (!session_bound && !legacy_token) {
            ack.status = Status::kUnauthorized;
            ack.subdomain = subdomain;
            ack.message = "invalid session binding";
            std::vector<std::uint8_t> reject_payload;
            if (EncodeHelloAck(ack, &reject_payload, nullptr)) {
                (void)WriteFrame(conn, m_config.with_checksum,
                                 FrameType::kHelloAck, reject_payload);
            }
            Emit("data connection rejected: session binding mismatch for " +
                 subdomain);
            session->Stop();
            return;
        }
        if (legacy_token) {
            // 兼容期：旧客户端只在 HELLO 回明文 token。仍要求 token 正确，
            // 但无法证明「就是注册这条子域的那条控制连接」（P0-2 客户端
            // 改为回传 session id 后即可删除这条旁路）。
            Emit("[tunnel] " + subdomain +
                 " 数据连接使用明文 token 兼容路径（建议客户端回传 session id）");
        }
        ack.status = Status::kOk;
        ack.subdomain = subdomain;
        ack.public_url = BuildPublicUrl(subdomain, entry->scheme);
        ack.message = "data";
        std::vector<std::uint8_t> payload;
        if (!EncodeHelloAck(ack, &payload, nullptr) ||
            !session->SendPayload(FrameType::kHelloAck, payload)) {
            session->Stop();
            return;
        }
        // per-stream 裸 TCP：握手完成后只读一个 kRawBind 帧；此后这条连接
        // 直接承载某个流的原始字节，不再进入 MuxSession 的帧化路径。
        if ((hello.flags & kHelloFlagRawStream) != 0) {
            if (!RawStreamEnabledFromEnv()) {
                Emit("raw data connection rejected: GO2CPP_TUNNEL_RAW_STREAM off");
                session->Stop();
                return;
            }
            frame::Frame bind_frame;
            std::string bind_error;
            if (!reader.Next(5000, &bind_frame, &bind_error) ||
                static_cast<FrameType>(bind_frame.type) != FrameType::kRawBind ||
                bind_frame.payload.size() != 4U) {
                Emit("raw data connection: malformed RAW_BIND: " + bind_error);
                session->Stop();
                return;
            }
            std::uint32_t raw_id = 0;
            for (std::size_t index = 0; index < 4U; ++index) {
                raw_id |= static_cast<std::uint32_t>(bind_frame.payload[index])
                          << (index * 8U);
            }
            // 先把连接从会话里摘出来，再 Stop：否则 Stop 会 shutdown 该 fd。
            TcpConn::Ptr raw_conn = session->DetachConn();
            session->Stop();
            if (raw_conn) {
                BindRawStream(subdomain, raw_id, raw_conn);
            }
            return;
        }
        ErrorPtr start_error;
        if (!session->Start(MuxSession::OnOpen(), &start_error)) {
            Emit("data session start failed: " + ErrorMessage(start_error));
            session->Stop();
            return;
        }
        std::size_t data_count = 0;
        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            entry->data_sessions.push_back(session);
            data_count = entry->data_sessions.size();
        }
        Emit("[tunnel] " + subdomain + " 数据连接 +1（当前 " +
             std::to_string(data_count) + "）");
        while (session->alive() && m_running.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        session->Shutdown("data connection closing");
        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            const auto found =
                std::find(entry->data_sessions.begin(),
                          entry->data_sessions.end(), session);
            if (found != entry->data_sessions.end()) {
                entry->data_sessions.erase(found);
            }
            data_count = entry->data_sessions.size();
        }
        session->Stop();
        Emit("[tunnel] " + subdomain + " 数据连接 -1（当前 " +
             std::to_string(data_count) + "）");
        return;
    }

    const std::string scheme = m_config.domain.empty() ? "path" : "host";
    ack.status = Status::kOk;
    ack.subdomain = subdomain;
    ack.public_url = BuildPublicUrl(subdomain, scheme);
    ack.message = local_target;
    // 顺序硬约束：Start -> Register -> HELLO_ACK。
    // 先 ACK 后 Register 会留一个「客户端已看到上线、服务端还查不到隧道」的
    // 窗口：客户端收到 ACK 就请求公网 URL，落在窗口里得到 404（本模块的
    // 接收线程从 Start 起才存在，所以 Start 必须先于 Register，否则并发
    // 请求打开流时对端 OPEN 可能先于注册到达）。
    ErrorPtr start_error;
    if (!session->Start(MuxSession::OnOpen(), &start_error)) {
        Emit("control session start failed: " + ErrorMessage(start_error));
        session->Stop();
        return;
    }
    const std::string peer = conn->PeerText();
    std::string reject_reason;
    if (!Register(subdomain, session, peer, local_target, scheme, tenant,
                  &reject_reason)) {
        // 同名在线 / 注册上限：必须回 kRejected，绝不能把失败当成功 ACK。
        HelloAck rejected;
        rejected.status = Status::kRejected;
        rejected.subdomain = subdomain;
        rejected.message = reject_reason;
        std::vector<std::uint8_t> reject_payload;
        if (EncodeHelloAck(rejected, &reject_payload, nullptr)) {
            (void)session->SendPayload(FrameType::kHelloAck, reject_payload);
        }
        Emit("tunnel rejected (" + std::string(StatusName(Status::kRejected)) +
             "): " + subdomain + " " + reject_reason);
        session->Stop();
        return;
    }
    std::vector<std::uint8_t> payload;
    if (!EncodeHelloAck(ack, &payload, nullptr) ||
        !session->SendPayload(FrameType::kHelloAck, payload)) {
        Emit("control handshake failed: cannot send ACK");
        // 注册已经发生：先摘掉再断开，否则留下「在线但不可用」的墓碑，
        // 公网请求会得到 502 而不是 404。
        Unregister(subdomain, session.get());
        session->Stop();
        return;
    }
    Emit("[tunnel] " + subdomain + " 上线 ← " + peer + " (" + local_target +
         ")  " + ack.public_url);
    if (m_metric_online != nullptr) {
        m_metric_online->Inc();
    }

    while (session->alive() && m_running.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (session->alive()) {
        session->Shutdown("server stopping");
    }
    Unregister(subdomain, session.get());
    session->Stop();
    if (m_metric_online != nullptr) {
        m_metric_online->Dec();
    }
    Emit("[tunnel] " + subdomain + " 下线");
}

void TunnelServer::HandlePublic(TcpConn::Ptr conn) {
    // RAII 登记：任何返回路径（含早期 400/404 分支）都要注销，否则 Stop()
    // 会一直持有一条已结束连接的 shared_ptr。此时 m_stop_ctx 若已被取消，
    // 下面的 RelayPipe::Run 会立即返回 false，不会再有阻塞。
    struct InflightGuard {
        TunnelServer* server;
        TcpConn* conn;
        ~InflightGuard() { server->UntrackInflight(conn); }
    } inflight_guard{this, conn.get()};
    TrackInflight(conn);
    std::string head_raw;
    std::string extra;
    std::string error;
    if (!ReadHttpHead(conn, &head_raw, &extra, &error)) {
        if (!error.empty() && error != "request head timeout" &&
            error != "connection closed before request head") {
            SendResponse(conn, 400, "Bad Request", "text/plain; charset=utf-8",
                         error + "\n");
        } else {
            conn->Shutdown();
        }
        return;
    }
    HttpHead head;
    if (!ParseHttpHead(head_raw, &head)) {
        SendResponse(conn, 400, "Bad Request", "text/plain; charset=utf-8",
                     "malformed request line\n");
        return;
    }
    if (head.method == "CONNECT") {
        SendResponse(conn, 405, "Method Not Allowed",
                     "text/plain; charset=utf-8",
                     "CONNECT is not supported by the HTTP tunnel\n");
        return;
    }

    // 内部运维端点：/__tunnel__/{metrics,status}。保留前缀先于租户路由处理，
    // 未知的 /__tunnel__ 子路径一律 404，绝不落到租户转发。--domain 模式下
    // 额外要求 Host 属于本服务（display_host / domain / 其子域）：反代回环
    // 场景仅靠来源无法识别调用者，否则任意 Host 都能读到在线隧道清单。
    // 路径模式（未配 --domain）保持历史行为：回环来源或 --metrics-token。
    const std::string path = ExtractPath(head.target);
    const std::size_t path_query = path.find('?');
    const std::string path_only =
        path_query == std::string::npos ? path : path.substr(0, path_query);
    if (path_only == "/__tunnel__" ||
        path_only.compare(0, sizeof(kInternalPathPrefix) - 1,
                          kInternalPathPrefix) == 0) {
        if (!m_config.domain.empty() &&
            !InternalHostAllowed(GetHeader(head, "host"), m_config.domain,
                                 m_display_host)) {
            const std::string denied_host =
                NormalizeHost(GetHeader(head, "host"));
            Emit("[tunnel] internal endpoint denied: host '" +
                 (denied_host.empty() ? std::string("<missing>") : denied_host) +
                 "' is outside domain " + m_config.domain);
            SendResponse(conn, 403, "Forbidden", "text/plain; charset=utf-8",
                         "host: internal endpoints are restricted to domain " +
                             ToLower(m_config.domain) + "\n");
            return;
        }
        HandleInternal(conn, head.method, path_only,
                       GetHeader(head, "x-tunnel-metrics-token"));
        return;
    }

    // 路由：先路径前缀，再 Host 子域名。
    RouteResult route;
    {
        const std::size_t query = path.find('?');
        const std::size_t path_end =
            query == std::string::npos ? path.size() : query;
        const std::size_t segment_end = std::min(
            path_end == 0 ? path.size() : path.find('/', 1), path_end);
        const std::string first =
            path.size() > 1 ? path.substr(1, segment_end - 1) : std::string();
        if (!first.empty() && IsValidSubdomain(first)) {
            route.candidate = first;
        }
        if (!first.empty() && IsValidSubdomain(first) && Lookup(first)) {
            route.matched = true;
            route.subdomain = first;
            route.prefix = "/" + first;
            std::string rest = path.substr(segment_end);
            if (rest.empty()) {
                rest = "/";
            } else if (rest.front() == '?') {
                rest = "/" + rest;
            }
            route.path = m_config.strip_prefix ? rest : path;
            route.host_mode = false;
        }
    }
    if (!route.matched && !m_config.domain.empty()) {
        const std::string host = NormalizeHost(GetHeader(head, "host"));
        const std::string suffix = "." + ToLower(m_config.domain);
        const bool in_domain =
            host.size() > suffix.size() &&
            host.compare(host.size() - suffix.size(), suffix.size(), suffix) ==
                0;
        if (!in_domain) {
            // 决策：--domain 模式下非本域 Host 返回 404，而不是 200 索引页。
            // 1) 本服务只发布 <sub>.<domain> 一种 URL；非本域 Host 是误配置
            //    或探测，索引页会把「域名没配好」伪装成「服务正常」，还会把
            //    在线隧道清单泄露给任何扫描器。
            // 2) 与「本域子域名无隧道」的 502 区分：404 表示「不是我」，502
            //    表示「是我的隧道但当前不可用」，运维据此能分清故障域。
            // 3) 运维端点 /__tunnel__/status 在路由之前返回，其 Host 归属
            //    校验在分派处单独完成（--domain 模式下外部 Host → 403）；
            //    path 模式（未配 --domain）仍按原语义给索引页。
            SendResponse(conn, 404, "Not Found", "text/plain; charset=utf-8",
                         "unknown host '" + host + "': this server serves " +
                             ToLower(m_config.domain) + "\n");
            return;
        }
        const std::string candidate =
            host.substr(0, host.size() - suffix.size());
        if (candidate.find('.') != std::string::npos ||
            !IsValidSubdomain(candidate)) {
            // 本域但层级/字符不合法（如 a.b.example.com）：不是本服务发布
            // 的 URL 形态，按「不存在的资源」处理，同样不落到索引页。
            SendResponse(conn, 404, "Not Found", "text/plain; charset=utf-8",
                         "no tunnel for host '" + host + "'\n");
            return;
        }
        if (Lookup(candidate)) {
            route.matched = true;
            route.subdomain = candidate;
            route.path = path;
            route.host_mode = true;
        } else {
            // Host 明确指向本域子域名、但隧道不存在/离线：必须 502。
            // 落到 404/索引页会让浏览器看到「目录」而非「隧道离线」，
            // 也会把客户端错误伪装成成功（P2-06 Host 模式 502 缺口）。
            SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                         "tunnel '" + candidate + "' is not registered\n");
            return;
        }
    }

    if (!route.matched && !route.candidate.empty() &&
        WasRecentlyOffline(route.candidate)) {
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "tunnel '" + route.candidate +
                         "' is offline (client disconnected)\n");
        return;
    }
    if (!route.matched) {
        if (path == "/" || path == "/index.html" || path.rfind("/?", 0) == 0) {
            std::vector<TunnelSnapshot> snapshots = tunnels();
            std::string body =
                "<!doctype html><html><head><meta charset=\"utf-8\">"
                "<title>Go2Cpp Tunnel</title><style>body{font-family:system-ui,"
                "sans-serif;margin:2rem;max-width:56rem}table{border-collapse:"
                "collapse;width:100%}th,td{border-bottom:1px solid #ddd;padding:"
                ".4rem .6rem;text-align:left;font-size:.95rem}code{background:"
                "#f4f4f4;padding:.1rem .3rem;border-radius:3px}</style></head>"
                "<body><h1>Go2Cpp Tunnel</h1>";
            if (snapshots.empty()) {
                body += "<p>当前没有在线隧道。在本地执行：<br><code>"
                        "tunnel-client --server &lt;vps&gt;:7443 --local 8080 "
                        "--subdomain shop</code></p>";
            } else {
                body += "<p>在线隧道：</p><table><tr><th>子域名</th><th>公网 "
                        "URL</th><th>本地目标</th><th>在线</th></tr>";
                for (const TunnelSnapshot& snapshot : snapshots) {
                    body += "<tr><td>" + HtmlEscape(snapshot.subdomain) +
                            "</td><td><a href=\"" +
                            HtmlEscape(snapshot.public_url) + "\">" +
                            HtmlEscape(snapshot.public_url) + "</a></td><td>" +
                            HtmlEscape(snapshot.local_target) + "</td><td>" +
                            std::to_string(snapshot.online_ms / 1000) +
                            " s</td></tr>";
                }
                body += "</table>";
            }
            body += "</body></html>";
            SendResponse(conn, 200, "OK", "text/html; charset=utf-8", body);
        } else {
            SendResponse(conn, 404, "Not Found", "text/plain; charset=utf-8",
                         "no tunnel for path " + path + "\n");
        }
        return;
    }

    std::shared_ptr<Entry> entry = Lookup(route.subdomain);
    if (!entry || !entry->session || !entry->session->alive()) {
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "tunnel '" + route.subdomain + "' is offline\n");
        return;
    }
    const std::string peer_ip_only = PeerAddressOnly(conn->PeerText());
    // C2 per-token ACL：cidr 规则是「公网访客来源 IP 允许列表」（nginx 的
    // per-location allow/deny 等价物）。判在开流之前，避免 ACL 拒绝也消耗
    // 隧道并发额度；403 而不是 404，避免把「被策略拒绝」伪装成「不存在」。
    // 失败关闭：ACL 模式下 entry 没有归属租户属于内部不变量破坏，直接 403。
    if (m_acl_enabled &&
        (!entry->tenant ||
         (entry->tenant->acl_governed &&
          !entry->tenant->AllowsIp(peer_ip_only)))) {
        if (m_metric_acl_denied != nullptr) {
            m_metric_acl_denied->Inc();
        }
        Emit("[tunnel] " + route.subdomain + " ACL denied public source " +
             peer_ip_only);
        SendResponse(conn, 403, "Forbidden", "text/plain; charset=utf-8",
                     "ACL: source address " + peer_ip_only +
                         " is not allowed for this tunnel\n");
        return;
    }
    // mux 流与 raw 流共用同一上限：raw 不建 MuxStream，streams_active() 不增长，
    // 必须把 entry->raw_active 一起算进来，否则 raw 流可无限并发。
    if (entry->session &&
        entry->session->streams_active() +
                entry->raw_active.load(std::memory_order_relaxed) >=
            m_config.max_streams_per_tunnel) {
        if (m_metric_streams_rejected != nullptr) {
            m_metric_streams_rejected->Inc();
        }
        SendResponse(conn, 503, "Service Unavailable",
                     "text/plain; charset=utf-8",
                     "tunnel '" + route.subdomain + "' is at stream limit\n");
        return;
    }
    MuxSession::Ptr session = PickSession(entry);
    if (!session || !session->alive()) {
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "tunnel '" + route.subdomain + "' has no live session\n");
        return;
    }
    // per-stream raw 按请求大小选择：大 body 走 raw（两端 socket 直接
    // splice，零用户态拷贝）；小请求与未知长度走 mux（省一次握手 RTT）。
    const std::int64_t request_content_length =
        ParseContentLengthValue(GetHeader(head, "content-length"));
    if (ShouldUseRawStream(request_content_length)) {
        // 上面的检查只是快速失败；并发抢占必须靠原子预留，否则多个请求可以
        // 同时通过检查、一起超过上限。
        if (!TryAcquireRawSlot(entry)) {
            if (m_metric_streams_rejected != nullptr) {
                m_metric_streams_rejected->Inc();
            }
            SendResponse(conn, 503, "Service Unavailable",
                         "text/plain; charset=utf-8",
                         "tunnel '" + route.subdomain +
                             "' is at raw stream limit\n");
            return;
        }
        std::string raw_prefix = RewriteRequestHead(
            head, route.path, peer_ip_only, route.prefix,
            m_config.strip_prefix && !route.host_mode, m_public_tls);
        raw_prefix += extra;
        ServeRawStream(conn, entry, std::move(raw_prefix));
        return;
    }
    MuxStream::Ptr stream = session->OpenStream(peer_ip_only, 0);
    if (!stream) {
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "cannot open tunnel stream\n");
        return;
    }

    // 把「重写后的头 + 已预读的 body」一起作为预置字节送进隧道。
    std::string prefix = RewriteRequestHead(
        head, route.path, peer_ip_only, route.prefix,
        m_config.strip_prefix && !route.host_mode, m_public_tls);
    prefix += extra;

    // T-04：协程上下文里用 FiberSocketStream（等待时让出 worker）；线程模式
    // （TLS / Windows / 运行时未启动）保持 SocketStream。
    std::unique_ptr<SocketStream> public_stream_thread;
    std::unique_ptr<detail::FiberSocketStream> public_stream_fiber;
    relay::Stream* public_base = nullptr;
    if (m_fiber_mode && detail::FiberRuntime::InFiber()) {
        public_stream_fiber.reset(new detail::FiberSocketStream(conn, 1000));
        public_base = public_stream_fiber.get();
    } else {
        public_stream_thread.reset(new SocketStream(conn, 1000));
        public_base = public_stream_thread.get();
    }
    PrefixedStream public_with_prefix(public_base, std::move(prefix));
    // 只有「路径前缀 + 强制 close」模式才按 Content-Length 主动收尾：
    // 子域名模式下一个隧道流可能承载多个 keep-alive 响应，不能提前关。
    // HEAD 请求的响应没有 body（RFC 7231 §4.3.2），必须把方法传进去：否则
    // CL 描述的是 GET 体积、body 永不到达，流永远不会完成（P0-1/T-01）。
    // 隧道侧：协程模式下用 MuxFiberStream（轮询 bytes_in 等待数据），避免
    // 阻塞式 MuxStream::Read 的条件变量卡住整条 worker 线程。
    std::unique_ptr<detail::MuxFiberStream> mux_fiber;
    relay::Stream* tunnel_stream = stream.get();
    if (m_fiber_mode && detail::FiberRuntime::InFiber()) {
        mux_fiber.reset(new detail::MuxFiberStream(stream));
        tunnel_stream = mux_fiber.get();
    }
    ResponseCompletionGuard public_guard(
        &public_with_prefix, tunnel_stream,
        m_config.strip_prefix && !route.host_mode, head.method == "HEAD");
    // 半关闭接线（C40）：与客户端侧对称。公网侧读到 EOF 只把 EOF 传播为
    // 隧道流的写半关闭（请求结束），隧道侧读到 EOF 只半关闭公网写方向
    // （响应结束），两方向各自等到「已读字节全部写出」后再传播。
    HalfCloseLink public_to_tunnel;
    public_to_tunnel.shutdown_write = [stream] {
        (void)stream->ShutdownWrite();
    };
    HalfCloseLink tunnel_to_public;
    tunnel_to_public.shutdown_write = [conn] { conn->ShutdownWrite(); };
    const bool half_close_on_eof =
        m_fiber_mode && detail::FiberRuntime::InFiber();
    HalfCloseTap public_tap(&public_guard, &public_to_tunnel, &tunnel_to_public,
                            half_close_on_eof);
    HalfCloseTap tunnel_tap(tunnel_stream, &tunnel_to_public, &public_to_tunnel,
                            half_close_on_eof);
    if (m_metric_streams != nullptr) {
        m_metric_streams->Inc();
    }
    relay::PipeConfig pipe_config;
    // 合并写：单次 Read 取 256 KiB，经 MuxStream::Write 一次 writev 发 4-5 帧，
    // syscall 从「每 32 KiB 一次」降到「每 256 KiB 一次」。
    pipe_config.copy_buf = 256U * 1024U;
    pipe_config.queue_cap = 512U * 1024U;
    pipe_config.write_timeout = std::chrono::milliseconds(30000);
    // splice 零拷贝：两端都必须是内核 socket。隧道侧是 MuxStream（用户态帧化），
    // NativeFd() 返回 -1，因此当前拓扑下恒回退 RelayPipe——保留接线是为了让
    // 「raw socket 对 socket」的转发（裸 TCP 隧道 / 后续 per-stream 数据通道）直接受益。
    if (m_fiber_mode && detail::FiberRuntime::InFiber()) {
        // T-04：两条协程双向中继（一方向本协程，另一方向投递给别的 worker）。
        // 每方向一份缓冲：协程模式下按 32 KiB 上限算（256 KiB × 2 方向 ×
        // 1000 并发 = 512 MB，会吃掉线程栈省下的全部内存收益）。
        const std::size_t fiber_buf =
            std::min<std::size_t>(pipe_config.copy_buf, 32U * 1024U);
        if (!detail::FiberRelay(*m_fiber_runtime, &public_tap, &tunnel_tap,
                                fiber_buf, 30000)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "server fiber relay ended with error: stream="
                << stream->id();
        }
    } else if (relay::SpliceEnabledFromEnv() && relay::SplicePipe::Supported() &&
        public_base->NativeFd() >= 0 && stream->NativeFd() >= 0) {
        relay::SplicePipe splice_pipe(public_base->NativeFd(),
                                      stream->NativeFd());
        ErrorPtr splice_error;
        if (!splice_pipe.Run(m_stop_ctx, &splice_error)) {
            // #14：splice 失败此前被 (void) 吞掉，raw 数据面故障不可观测。
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "server splice ended: "
                << (splice_error ? splice_error->Message()
                                 : std::string("(cancelled)"));
        }
    } else {
        relay::RelayPipe pipe(&public_tap, &tunnel_tap, pipe_config);
        ErrorPtr pipe_error;
        if (!pipe.Run(m_stop_ctx, &pipe_error)) {
            // 数据面失败此前被 `(void)Run(...)` 静默吞掉：Windows 上整条隧道
            // 转发返回空响应，测试只看到「状态码 0」，没有任何线索。
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "server relay pipe ended: "
                << (pipe_error ? pipe_error->Message() : std::string("(null)"));
        }
    }
    stream->Close();
    conn->Shutdown();
}

/**
 * @brief 为 raw 流原子预留一格并发额度（mux 流 + raw 流共用上限）。
 *
 * @param entry [in] 目标隧道记录；可为空（为空返回 false）。借用，不转移所有权。
 * @return
 * - true：`entry->raw_active` 已加 1，调用方**必须**在流结束时减回；
 * - false：已到 `max_streams_per_tunnel`，调用方应返回 503，不要建流。
 *
 * ## 定位
 * raw 路径的唯一并发闸门：raw 不建 MuxStream，`streams_active()` 不增长，
 * 缺了它单隧道可以无限并发裸 TCP 流，把 fd / 线程打满。
 *
 * ## 步骤
 * step1. 读取当前 raw 计数作为 CAS 的期望值；
 * step2. 若已到上限（或 mux 流数已占满剩余额度）直接失败；
 * step3. CAS 抢占一格，失败说明其它线程先占，回到 step1 重试。
 *
 * ## 并发/失败语义
 * - 任意线程可调；CAS 保证 raw 计数精确不超限，不需要外部锁。
 * - 不抛异常；失败时计数保持原值。
 * - 不变量：返回 true 后 `raw_active` 至少为旧值 + 1，直到调用方归还。
 */
bool TunnelServer::TryAcquireRawSlot(const std::shared_ptr<Entry>& entry) {
    if (!entry) {
        return false;
    }
    const std::size_t limit = m_config.max_streams_per_tunnel;
    std::size_t active = entry->raw_active.load(std::memory_order_relaxed);
    for (;;) {
        // step2: active < limit 才可能还有剩余；mux 流数占满剩余额度同样失败。
        if (active >= limit) {
            return false;
        }
        const std::size_t mux_active =
            entry->session ? entry->session->streams_active() : 0;
        if (mux_active >= limit - active) {
            return false;
        }
        // step3: 抢占一格；失败时 active 被刷新成最新值，直接重试。
        if (entry->raw_active.compare_exchange_weak(active, active + 1,
                                                    std::memory_order_acq_rel,
                                                    std::memory_order_relaxed)) {
            return true;
        }
    }
}

void TunnelServer::ServeRawStream(const TcpConn::Ptr& conn,
                                 const std::shared_ptr<Entry>& entry,
                                 std::string prefix) {
    // 额度由 HandlePublic 通过 TryAcquireRawSlot 预留；RAII 保证所有返回路径
    // （含早期错误）都归还，否则一次失败就把上限永久占掉一格。
    struct RawSlotLease {
        std::atomic<std::size_t>* active = nullptr;
        ~RawSlotLease() {
            if (active != nullptr) active->fetch_sub(1, std::memory_order_acq_rel);
        }
    } lease{entry ? &entry->raw_active : nullptr};
    MuxSession::Ptr control = entry ? entry->session : nullptr;
    if (!control || !control->alive()) {
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "tunnel has no live control session\n");
        return;
    }
    const std::uint32_t stream_id = control->AllocateStreamId();
    if (stream_id == 0) {
        SendResponse(conn, 503, "Service Unavailable",
                     "text/plain; charset=utf-8",
                     "cannot allocate raw stream id\n");
        return;
    }
    auto waiter = std::make_shared<RawWaiter>();
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        entry->raw_waiters[stream_id] = waiter;
    }
    if (!control->SendOpenRaw(stream_id, HostOnly(conn->PeerText()), 0)) {
        std::lock_guard<std::mutex> lock(entry->mutex);
        entry->raw_waiters.erase(stream_id);
        SendResponse(conn, 502, "Bad Gateway", "text/plain; charset=utf-8",
                     "cannot send OPEN_RAW\n");
        return;
    }
    TcpConn::Ptr data_conn;
    {
        std::unique_lock<std::mutex> lock(waiter->mutex);
        // 停止时不能只等 `raw_bind_timeout_ms`（默认 10 s）：`Stop()` 会逐流
        // 叠加这个等待，并发 raw 流时关闭被拖到几十秒（§8.4 #11）。
        // 取消上下文只置标志、**不会 notify 本条件变量**，因此分片等待
        // （100 ms 一格），每格醒来重查 stop / bound；取消后最多延迟 100 ms。
        const auto bind_deadline =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(
                std::max(100, m_config.raw_bind_timeout_ms));
        for (;;) {
            if (waiter->bound) {
                break;
            }
            if (m_stop_ctx != nullptr && m_stop_ctx->IsDone()) {
                break;
            }
            if (std::chrono::steady_clock::now() >= bind_deadline) {
                break;
            }
            waiter->cv.wait_for(lock, std::chrono::milliseconds(100));
        }
        data_conn = waiter->conn;
    }
    {
        std::lock_guard<std::mutex> lock(entry->mutex);
        entry->raw_waiters.erase(stream_id);
    }
    if (!data_conn) {
        // 区分「服务端正在停」与「客户端迟迟不建数据通道」：前者回 503
        // 让公网客户端快速重试别的实例，后者保持 504。
        if (m_stop_ctx != nullptr && m_stop_ctx->IsDone()) {
            SendResponse(conn, 503, "Service Unavailable",
                         "text/plain; charset=utf-8",
                         "tunnel server is stopping\n");
        } else {
            SendResponse(conn, 504, "Gateway Timeout",
                         "text/plain; charset=utf-8",
                         "raw data channel bind timeout\n");
        }
        return;
    }
    // 已读走的 HTTP 头（含预读 body）必须先写进数据通道，再交给 splice；
    // 否则本地服务收到的请求缺头。
    // 已读走的 HTTP 头（含预读 body）必须先写进数据通道，再交给 splice；
    // 否则本地服务收到的请求缺头。分段写 + 每段查停止：单段最长阻塞 3 s
    // （原整段 30 s），`Stop()` 后最多阻塞一段即退出（§8.4 #12）。
    if (!prefix.empty()) {
        std::size_t prefix_offset = 0;
        while (prefix_offset < prefix.size()) {
            if (m_stop_ctx != nullptr && m_stop_ctx->IsDone()) {
                data_conn->Shutdown();
                conn->Shutdown();
                return;
            }
            const std::size_t chunk =
                std::min<std::size_t>(prefix.size() - prefix_offset,
                                      64U * 1024U);
            if (!data_conn->WriteAll(prefix.data() + prefix_offset, chunk,
                                     3000, nullptr)) {
                data_conn->Shutdown();
                conn->Shutdown();
                return;
            }
            prefix_offset += chunk;
        }
    }
    if (m_metric_streams != nullptr) {
        m_metric_streams->Inc();
    }
    // splice 只在 Linux 可用（零拷贝）。Windows/其他平台走用户态双向中继：
    // 数据面语义一致，代价是多一次 32 KiB 缓冲拷贝。此前这里只有 splice 一条
    // 路径，SplicePipe::Run 在 Windows 立即返回 unsupported -> 数据面直接断开，
    // 表现为「经隧道的 HTTP 请求得到空响应」（2026-11-11 实测）。
    if (relay::SplicePipe::Supported()) {
        relay::SplicePipe splice_pipe(conn->fd(), data_conn->fd());
        ErrorPtr splice_error;
        if (!splice_pipe.Run(m_stop_ctx, &splice_error)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "raw splice ended: "
                << (splice_error ? splice_error->Message()
                                 : std::string("(cancelled)"));
        }
    } else {
        std::string relay_error;
        if (!RelayBytes(*conn, *data_conn, &relay_error, m_config.idle_timeout_ms)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "raw relay ended: " << relay_error;
        }
    }
    data_conn->Shutdown();
    conn->Shutdown();
}

void TunnelServer::BindRawStream(const std::string& subdomain,
                                 std::uint32_t stream_id,
                                 const TcpConn::Ptr& conn) {
    std::shared_ptr<RawWaiter> waiter;
    const std::shared_ptr<Entry> entry = Lookup(subdomain);
    if (entry) {
        std::lock_guard<std::mutex> lock(entry->mutex);
        const auto found = entry->raw_waiters.find(stream_id);
        if (found != entry->raw_waiters.end()) {
            waiter = found->second;
        }
    }
    if (!waiter) {
        Emit("[tunnel] raw bind 无等待者: " + subdomain + " stream=" +
             std::to_string(stream_id));
        if (conn) {
            conn->Shutdown();
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(waiter->mutex);
        waiter->conn = conn;
        waiter->bound = true;
    }
    waiter->cv.notify_all();
}

void TunnelServer::Emit(const std::string& message) const {
    EventHandler handler;
    {
        std::lock_guard<std::mutex> lock(m_event_mutex);
        handler = m_event_handler;
    }
    if (handler) {
        handler(message);
    }
}

void TunnelServer::set_event_handler(EventHandler handler) {
    std::lock_guard<std::mutex> lock(m_event_mutex);
    m_event_handler = std::move(handler);
}

std::string TunnelServer::BuildPublicUrl(const std::string& subdomain,
                                         const std::string& scheme) const {
    const std::string prefix = m_public_tls ? "https://" : "http://";
    const std::uint16_t default_port = m_public_tls ? 443 : 80;
    std::string url = prefix;
    if (!m_config.domain.empty() && scheme == "host") {
        url += subdomain + "." + m_config.domain;
        if (m_public_port != default_port) {
            url += ":" + std::to_string(m_public_port);
        }
        url += "/";
        return url;
    }
    url += m_display_host + ":" + std::to_string(m_public_port) + "/" +
           subdomain + "/";
    return url;
}

std::shared_ptr<TunnelServer::Entry> TunnelServer::Lookup(
    const std::string& subdomain) const {
    std::lock_guard<std::mutex> lock(m_tunnels_mutex);
    const auto found = m_tunnels.find(subdomain);
    if (found == m_tunnels.end()) {
        return nullptr;
    }
    return found->second;
}

std::shared_ptr<TunnelServer::Entry> TunnelServer::Register(
    const std::string& subdomain, const MuxSession::Ptr& session,
    const std::string& peer, const std::string& local_target,
    const std::string& scheme,
    const std::shared_ptr<const detail::TunnelAclTenant>& tenant,
    std::string* reject_reason) {
    if (reject_reason != nullptr) {
        reject_reason->clear();
    }
    // C2 ACL 的第二道闸（Allocate 路径）：HandleControl 已判过一次，这里再判
    // 保证「任何注册入口」都不能绕过；失败原因与握手拒绝文案保持一致。
    if (m_acl_enabled) {
        std::string acl_error;
        if (!tenant) {
            acl_error = "ACL: missing tenant identity";
        } else if (tenant->acl_governed && !tenant->AllowsIp(PeerAddressOnly(peer))) {
            acl_error = "ACL: source address not allowed for this token";
        } else if (tenant->acl_governed &&
                   !tenant->AllowsSubdomain(subdomain, m_config.domain)) {
            acl_error = "ACL: subdomain not allowed for this token";
        }
        if (!acl_error.empty()) {
            if (reject_reason != nullptr) {
                *reject_reason = acl_error;
            }
            if (m_metric_acl_denied != nullptr) {
                m_metric_acl_denied->Inc();
            }
            Emit("[tunnel] register rejected (" + acl_error + "): " +
                 subdomain);
            return nullptr;
        }
    }
    auto entry = std::make_shared<Entry>();
    entry->subdomain = subdomain;
    entry->tenant = tenant;
    entry->session_id = MakeSessionId(tenant ? tenant->token : m_config.token,
                                      subdomain);
    entry->session = session;
    entry->peer = peer;
    entry->local_target = local_target;
    entry->scheme = scheme;
    entry->started_ms = NowMs();
    std::string reason;
    std::shared_ptr<Entry> stale;
    {
        std::lock_guard<std::mutex> lock(m_tunnels_mutex);
        const auto found = m_tunnels.find(subdomain);
        if (found != m_tunnels.end()) {
            const std::shared_ptr<Entry>& existing = found->second;
            const bool online =
                existing && existing->session && existing->session->alive();
            if (online) {
                // 禁止顶替：同名在线会话绝不被后来者替换。旧实现「以最新
                // 连接为准」会让持 token 的任意客户端抢走别人的子域。
                reason = "subdomain '" + subdomain + "' is already in use";
            } else {
                // 旧会话已死但 worker 还没 Unregister（200 ms 轮询窗口）：
                // 允许接管，否则正常重连会被误拒。
                stale = existing;
            }
        }
        if (reason.empty() && m_config.max_registrations != 0 &&
            m_tunnels.size() >= m_config.max_registrations) {
            reason = "server registration limit reached (" +
                     std::to_string(m_config.max_registrations) + ")";
        }
        if (reason.empty()) {
            m_tunnels[subdomain] = entry;
        }
    }
    if (!reason.empty()) {
        if (reject_reason != nullptr) {
            *reject_reason = reason;
        }
        Emit("[tunnel] register rejected: " + reason);
        return nullptr;
    }
    if (stale) {
        // 只清理已死会话残留的数据连接；控制会话本身已 alive()==false。
        std::vector<MuxSession::Ptr> old_data;
        {
            std::lock_guard<std::mutex> lock(stale->mutex);
            old_data.swap(stale->data_sessions);
        }
        for (const MuxSession::Ptr& data : old_data) {
            if (data) {
                data->Shutdown("stale registration replaced");
            }
        }
    }
    return entry;
}

std::string TunnelServer::MakeSessionId(const std::string& owner_token,
                                        const std::string& subdomain) const {
    return DeriveSessionId(owner_token, subdomain);
}

TunnelServer::ConnectionLease::~ConnectionLease() {
    if (counter) {
        counter->fetch_sub(1, std::memory_order_acq_rel);
    }
}

std::shared_ptr<TunnelServer::ConnectionLease>
TunnelServer::TryReserveConnection() {
    const std::size_t limit = m_config.max_connections;
    // 先构造空租约：只有 CAS 成功后才把 counter 挂上去。否则超限返回
    // nullptr 时租约析构会把**没有成功占用**的名额减一，计数下沉后又能
    // 多接受连接（实测 1100 连接时 1050 被接受、只有 50 个 503）。
    auto lease = std::make_shared<ConnectionLease>();
    std::size_t current = m_connection_count->load(std::memory_order_relaxed);
    for (;;) {
        if (limit != 0 && current >= limit) {
            return nullptr;
        }
        if (m_connection_count->compare_exchange_weak(
                current, current + 1, std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            lease->counter = m_connection_count;
            return lease;
        }
    }
}

std::size_t TunnelServer::registration_count() const {
    std::lock_guard<std::mutex> lock(m_tunnels_mutex);
    return m_tunnels.size();
}

void TunnelServer::Unregister(const std::string& subdomain,
                              const MuxSession* session) {
    std::lock_guard<std::mutex> lock(m_tunnels_mutex);
    const auto found = m_tunnels.find(subdomain);
    if (found == m_tunnels.end()) {
        return;
    }
    if (session != nullptr && found->second->session.get() != session) {
        return;  // 已被更新的注册替换
    }
    m_tunnels.erase(found);
    const std::int64_t now = NowMs();
    m_offline[subdomain] = now;
    for (auto it = m_offline.begin(); it != m_offline.end();) {
        if (now - it->second > 300000) {
            it = m_offline.erase(it);
        } else {
            ++it;
        }
    }
}

bool TunnelServer::WasRecentlyOffline(const std::string& subdomain) const {
    std::lock_guard<std::mutex> lock(m_tunnels_mutex);
    const auto found = m_offline.find(subdomain);
    if (found == m_offline.end()) {
        return false;
    }
    return NowMs() - found->second < 300000;
}

std::vector<TunnelSnapshot> TunnelServer::tunnels() const {
    std::vector<std::shared_ptr<Entry>> entries;
    {
        std::lock_guard<std::mutex> lock(m_tunnels_mutex);
        entries.reserve(m_tunnels.size());
        for (const auto& item : m_tunnels) {
            entries.push_back(item.second);
        }
    }
    std::vector<TunnelSnapshot> snapshots;
    snapshots.reserve(entries.size());
    const std::int64_t now = NowMs();
    for (const std::shared_ptr<Entry>& entry : entries) {
        TunnelSnapshot snapshot;
        snapshot.subdomain = entry->subdomain;
        snapshot.public_url = BuildPublicUrl(entry->subdomain, entry->scheme);
        snapshot.peer = entry->peer;
        snapshot.local_target = entry->local_target;
        snapshot.scheme = entry->scheme;
        if (entry->session) {
            snapshot.streams_active = entry->session->streams_active();
            snapshot.streams_total = entry->session->streams_total();
            snapshot.bytes_in = entry->session->bytes_in();
            snapshot.bytes_out = entry->session->bytes_out();
        }
        snapshot.online_ms = now - entry->started_ms;
        snapshot.draining = entry->draining.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            snapshot.data_connections = entry->data_sessions.size();
        }
        snapshots.push_back(std::move(snapshot));
    }
    std::sort(snapshots.begin(), snapshots.end(),
              [](const TunnelSnapshot& left, const TunnelSnapshot& right) {
                  return left.subdomain < right.subdomain;
              });
    return snapshots;
}

std::string TunnelServer::PublicUrlFor(const std::string& subdomain) const {
    const std::shared_ptr<Entry> entry = Lookup(subdomain);
    if (!entry) {
        return {};
    }
    return BuildPublicUrl(entry->subdomain, entry->scheme);
}

/**
 * @brief 起一个 detached 工作线程，并在共享记账块里登记它的存活。
 *
 * @param task [in] 工作体；所有权移交给本函数（成功时由工作线程执行）。
 *        任务必须能在 `WaitWorkers` 的窗口内结束，否则 `Stop()` 超时返回。
 *
 * @return true 表示工作线程已创建；false 表示线程创建失败，调用方**必须**
 *         拒绝/关闭连接（计数回滚、ERROR 日志、指标已在本函数完成）。
 *
 * ## 定位
 * 服务端所有后台工作（控制连接、公网连接）的唯一入口。记账漏计或漏减会
 * 让 `WaitWorkers` 超时，对象析构后线程仍访问 this——TSan 实测的
 * condvar use-after-destroy 正是这么来的。
 *
 * ## 步骤
 * step1. 取记账块强引用：worker 线程持有副本，与对象析构解耦；
 * step2. 锁内判定 `stopping` 并递增 `active`，与 `Stop()` 的置位互斥；
 * step3. 已停止时同步执行任务，绝不新建 detached 线程；
 * step4. 线程体在**同一把锁内**递减并 notify，保证等待方看到 0 时本线程
 *        对 cv 的访问已经结束。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；`task` 内部不得再调用 `Stop()`（会自等待）。
 * - 原子性：计数增减与 `stopping` 判定都在 `registry->mutex` 下。
 * - 失败语义：不抛异常；构造线程失败时计数回滚、递增
 *   `go2cpp_tunnel_spawn_failures_total`、写 ERROR 日志并返回 false。
 * - 不变量：正常返回时 `active` 已包含本任务（stopping 分支除外）。
 */
bool TunnelServer::Spawn(std::function<void()> task) {
    // step1: 强引用记账块，worker 退出时即使本对象已析构也安全。
    const std::shared_ptr<WorkerRegistry> registry = m_workers;
    bool stopping = false;
    {
        // step2: 与 Stop() 的 stopping 置位同锁，避免"判定未停止"与
        // "Stop 已结束等待"交错后仍新建 detached 线程。
        std::lock_guard<std::mutex> lock(registry->mutex);
        stopping = registry->stopping;
        if (!stopping) {
            ++registry->active;
        }
    }
    if (stopping) {
        // step3: 已进入 Stop()：同步执行，绝不新建线程。
        task();
        return true;
    }
    // step4: 失败出口（T-03）：回滚计数、递增指标、写 ERROR 日志，
    // 返回 false 让调用方拒绝连接——绝不静默丢掉 task。
    const auto spawn_failed = [&](const char* kind, int code,
                                  const char* detail) -> bool {
        std::size_t active_now = 0;
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            active_now = --registry->active;
        }
        registry->cv.notify_all();
        if (m_metric_spawn_failures != nullptr) {
            m_metric_spawn_failures->Inc();
        }
        std::string message = "[tunnel] ERROR spawn failed: cannot create ";
        message += "worker thread (";
        message += kind;
        message += "; errno=";
        message += std::to_string(code);
        message += " (";
        message += std::generic_category().message(code);
        message += "); detail=";
        message += detail;
        message += "; active=";
        message += std::to_string(active_now);
        message += ")";
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error")) << message;
        Emit(message);
        return false;
    };
    try {
        // step5: 递减与 notify 同在锁内——这是等待方可以安全析构的前提。
        std::thread([registry, task = std::move(task)]() mutable {
            task();
            std::lock_guard<std::mutex> lock(registry->mutex);
            --registry->active;
            registry->cv.notify_all();
        }).detach();
        return true;
    } catch (const std::system_error& error) {
        return spawn_failed("std::system_error", error.code().value(),
                            error.what());
    } catch (const std::exception& error) {
        return spawn_failed("std::exception", errno, error.what());
    } catch (...) {
        return spawn_failed("unknown exception", errno, "unknown");
    }
}

bool TunnelServer::WaitWorkers(int timeout_ms) {
    const std::shared_ptr<WorkerRegistry> registry = m_workers;
    std::unique_lock<std::mutex> lock(registry->mutex);
    return registry->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [&registry] { return registry->active == 0; });
}

}  // namespace tunnel
}  // namespace go2cpp
