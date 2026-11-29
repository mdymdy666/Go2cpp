/**
 * @file client.cpp
 * @brief `TunnelClient` 实现：注册、重连退避、每流对接本地 TCP。
 *
 * @details 状态机（由 `RunLoop` 驱动）：
 *
 * ```
 *   [未连接] --dial--> [握手] --ACK ok--> [在线] --断线--> [退避] --> [未连接]
 *                        |                  |
 *                        +--ACK 拒绝--> 停止（不再重试）
 * ```
 *
 * 注册被**明确拒绝**（版本不符 / token 错误 / 子域名非法）时不重试——重试
 * 也只会得到同样结果，会把日志刷爆。只有网络类失败才退避重连。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/tunnel/client.hpp"

// T-04：协程运行时与流适配器定义在 server.hpp 的 detail 命名空间里（两端共用
// 一份实现；该头文件不反向依赖 client）。
#include "go2cpp/tunnel/server.hpp"

#include "go2cpp/hash/sha256.hpp"
#include "go2cpp/logging/log.hpp"
#include "go2cpp/relay/splice_pipe.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <new>
#include <utility>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace go2cpp {
namespace tunnel {
namespace {

/// `Stop()` 等待转发线程退出的上限（毫秒），与 server 侧同口径。
constexpr int kStopTimeoutMs = 15000;

/// 是否要求 TLS（`GO2CPP_TUNNEL_TLS` 为真）。TLS 下数据面保持线程模式：
/// 控制连接是密文，`MuxStream::Write` 内部的 `SSL_write` 会把协程 worker
/// 卡住，而 TLS 不在本次改动范围（net.cpp 只读）。
bool TlsEnabledFromEnv() {
    const char* value = std::getenv("GO2CPP_TUNNEL_TLS");
    if (value == nullptr) {
        return false;
    }
    std::string text(value);
    for (char& character : text) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return text == "1" || text == "true" || text == "on" || text == "yes";
}

/// 空闲回收的默认阈值（毫秒）：连续这么久没有在途流就把空闲堆还给内核。
///
/// 为什么是 60 s（T-08）：见 `TunnelClient::MaybeReleaseIdleHeap` 的注释。
/// 环境变量 `GO2CPP_TUNNEL_TRIM_IDLE_MS` 可覆盖（0 = 关闭），仅供压测/定位。
constexpr std::int64_t kIdleTrimDefaultMs = 60000;

/// 解析空闲回收阈值；非法值（空/非数字/超 1 h）回退到默认值。
///
/// 只接受纯十进制数字：负数、`60s` 之类的写法一律按默认值处理，避免把
/// 手写错误的配置解释成「永不回收」或「每次轮询都回收」。
std::int64_t TrimIdleMsFromEnv() {
    const char* raw = std::getenv("GO2CPP_TUNNEL_TRIM_IDLE_MS");
    if (raw == nullptr || *raw == '\0') {
        return kIdleTrimDefaultMs;
    }
    std::int64_t value = 0;
    for (const char* cursor = raw; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
            return kIdleTrimDefaultMs;
        }
        value = value * 10 + (*cursor - '0');
        if (value > 3600000) {
            return 3600000;
        }
    }
    return value;
}

/// 是否允许调优宿主进程的分配器参数（默认开）。
///
/// `TunnelClient` 是库类，`mallopt` 作用于整个进程；给嵌入方留一个逃生口：
/// `GO2CPP_TUNNEL_ALLOC_TUNE=0` 时不碰任何全局 malloc 参数。
bool AllocTuneEnabled() {
    const char* raw = std::getenv("GO2CPP_TUNNEL_ALLOC_TUNE");
    if (raw == nullptr || *raw == '\0') {
        return true;
    }
    return !(raw[0] == '0' && raw[1] == '\0');
}

/// 把 glibc 各 arena 顶部的空闲页还给内核；非 glibc 平台是空操作。
///
/// 只回收 top chunk：散落在 bin 里的 free chunk 要等分配器把它们并回 top
/// 才收得回，所以调用点必须保证「已经没有在途流」（见
/// `TunnelClient::MaybeReleaseIdleHeap`）。
void ReleaseFreeHeap() {
#if defined(__GLIBC__)
    (void)malloc_trim(0);
#endif
}

/// `steady_clock` 毫秒时间戳；只用于间隔判断，与墙钟无关。
std::int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 拒绝路径**不再**设「硬上限后直接 Close」的阈值：超限一律回 503（见
// HandleOpen）。每会话可同时存活的流由 mux 层 `max_streams` 兜底，拒绝线程
// 只写一个小响应就退出，不会无限堆积。

/// 生成给浏览器的错误响应（本地服务连不上时隧道里直接回一个 502）。
std::string LocalErrorResponse(int code, const char* reason,
                               const std::string& detail) {
    const std::string body = std::string("tunnel: ") + detail + "\n";
    return "HTTP/1.1 " + std::to_string(code) + " " + reason +
           "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

/// 数据连接回传的会话绑定 id（32 个小写 hex 字符）；token 为空返回空串。
///
/// @details 算法必须与服务端 `DeriveSessionId`（src/tunnel/server.cpp）逐字节
///          一致：`sha256("go2cpp-tunnel-session-v1" \x1f token \x1f subdomain)`
///          取前 16 字节转小写 hex（常量见 protocol.hpp 的 `kSessionIdDomain` /
///          `kSessionIdHexLen`）。服务端把它与注册控制连接时算出的 session_id
///          做常量时间比较，不一致的数据连接直接拒绝——只凭子域名不能再挂
///          数据连接截获流量（安全审查 P0「子域顶替」的客户端配套）。
std::string DeriveDataSessionId(const std::string& token,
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
    static const char kHexDigits[] = "0123456789abcdef";
    std::string session_id(kSessionIdHexLen, '\0');
    for (std::size_t index = 0; index < kSessionIdHexLen / 2; ++index) {
        session_id[index * 2] = kHexDigits[digest[index] >> 4U];
        session_id[index * 2 + 1] = kHexDigits[digest[index] & 0x0FU];
    }
    return session_id;
}

/// 数据连接是否回退明文 token（旧服务端兼容开关，默认关）。
///
/// @details 服务端 ee7117b 起强制 session id；只有更早的服务端才只认
///          `HELLO.token == 配置 token`。升级顺序应为「先服务端、后客户端」；
///          必须反序时设 `GO2CPP_TUNNEL_LEGACY_DATA_TOKEN=1` 过渡。退化后
///          服务端会打「明文 token 兼容路径」提示，且子域顶替风险重新出现
///          ——只作临时逃生口。
bool LegacyDataTokenEnabled() {
    const char* raw = std::getenv("GO2CPP_TUNNEL_LEGACY_DATA_TOKEN");
    if (raw == nullptr) {
        return false;
    }
    return !(raw[0] == '0' && raw[1] == '\0');
}

/// 控制连接是否回退「HELLO 带明文 token」（旧服务端兼容开关，默认关）。
///
/// @details v2 起控制连接 HELLO 的 `token` 留空：鉴权已由 `kChallenge` /
///          `kAuth` 的 PSK 应答完成，长期凭证不再上线（未启 TLS 时明文 token
///          可被同链路旁路嗅探）。只有「新客户端 + 仍比对明文 token 的极旧
///          服务端」才需要设 `GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1` 过渡。
bool LegacyControlTokenEnabled() {
    const char* raw = std::getenv("GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN");
    if (raw == nullptr) {
        return false;
    }
    return !(raw[0] == '0' && raw[1] == '\0');
}

}  // namespace

TunnelClient::TunnelClient(TunnelClientConfig config)
    : m_config(std::move(config)) {
    // 构造时定一次：RunLoop 线程只读，不随 Start/Stop 变化。
    m_idle_trim_ms = TrimIdleMsFromEnv();
#if defined(__GLIBC__)
    // T-08 主修复：禁止 glibc 动态上调 mmap 阈值。
    //
    // 默认阈值 128 KiB；第一次 free 一个 >128 KiB 的 **mmap** 块时，glibc 把
    // 阈值抬到该块大小（上限 32 MiB）并令 trim 阈值 = 2×它。之后每流
    // 2×256 KiB 的 `RelayPipe` 读缓冲改从**线程 arena** 分配；线程退出后
    // arena 保留、free chunk 被顶部的长期小对象钉住无法并回 top，RSS 就
    // 永久常驻（1000 并发后实测 66 MB，压测报告里是 135 MB）。
    //
    // 固定回 128 KiB：大块（RelayPipe 读缓冲、256 KiB 合并写缓冲）一律走
    // mmap，free 即 munmap；trim 阈值同时钉在 128 KiB，free 后 top 一超标就
    // 归还。实测（1000 并发 ×3 轮）峰值 112→45 MB、结束后 66→10 MB，3 轮
    // 总耗时不变（3.0 s）。这是进程级参数，嵌入方可用
    // `GO2CPP_TUNNEL_ALLOC_TUNE=0` 关闭后自行管理。
    if (AllocTuneEnabled()) {
        (void)mallopt(M_MMAP_THRESHOLD, 128 * 1024);
        (void)mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    }
#endif
    if (!m_config.token.empty()) {
        m_psk = DerivePsk(m_config.token);
        m_auth_required = true;
    }
    go2cpp::metrics::Registry& registry = go2cpp::metrics::Registry::Default();
    m_metric_reconnects = &registry.GetCounter(
        "go2cpp_tunnel_client_reconnects_total", "Client reconnect attempts");
    m_metric_streams = &registry.GetCounter(
        "go2cpp_tunnel_client_streams_total", "Local streams relayed by client");
    m_metric_rejected = &registry.GetCounter(
        "go2cpp_tunnel_client_streams_rejected_total",
        "Streams rejected by the client concurrency limit (HTTP 503)");
    m_metric_online = &registry.GetGauge("go2cpp_tunnel_client_online",
                                         "Whether this client is online");
}

TunnelClient::~TunnelClient() { Stop(); }

bool TunnelClient::Start(ErrorPtr* err) {
    if (m_running.exchange(true)) {
        if (err != nullptr) {
            *err = NewError("tunnel: client already started");
        }
        return false;
    }
    // 每个客户端一个可取消上下文：Stop() 用它打断所有在途 RelayPipe。
    // 必须在起线程之前建好——worker 只读 m_stop_ctx，Stop() 只触发
    // m_stop_cancel，二者不写同一个成员，无数据竞争。
    auto stop_signal = Context::WithCancel(Context::Background());
    m_stop_ctx = std::move(stop_signal.first);
    m_stop_cancel = std::move(stop_signal.second);
    // 重启复位（A4 新 P1）：Stop() 把 workers->stopping 置 true、m_data_started
    // 置 false 后不再改回；不复位则 Stop→Start 后 HandleOpen 直接走 503 分支、
    // 数据连接永不重建（我只修了 server 侧，client 侧同样要复位）。
    {
        std::lock_guard<std::mutex> lock(m_workers->mutex);
        m_workers->stopping = false;
    }
    m_data_started.store(false, std::memory_order_release);
    // 重启复位的另一半：上次因 fatal 停下的客户端再次 Start 时必须重新允许
    // 连接，否则 RunLoop 首次判断就退出（表现为「启动即停」）。
    m_fatal.store(false, std::memory_order_release);
    // T-04：数据面协程运行时（TLS 下保持线程模式，原因见 server.hpp）。
    m_fiber_mode = false;
#if !defined(_WIN32)
    if (!TlsEnabledFromEnv()) {
        m_fiber_runtime.reset(new (std::nothrow) detail::FiberRuntime());
        if (m_fiber_runtime && m_fiber_runtime->Start(4, 32U * 1024U)) {
            m_fiber_mode = true;
        } else {
            m_fiber_runtime.reset();
        }
    }
#endif
    try {
        m_run_thread = std::thread([this] { RunLoop(); });
    } catch (const std::exception& error) {
        m_running.store(false);
        if (err != nullptr) {
            *err = NewError(std::string("tunnel: start thread: ") + error.what());
        }
        return false;
    }
    return true;
}

void TunnelClient::Stop() {
    if (!m_running.exchange(false, std::memory_order_acq_rel)) {
        // 未启动/已停止。防御：若运行线程仍 joinable（状态被其它路径置停），
        // 也必须 join——`std::thread` 析构时 joinable 会直接 std::terminate，
        // 这正是 P1-01 core dump 的触发形态。
        if (m_run_thread.joinable()) {
            if (m_run_thread.get_id() == std::this_thread::get_id()) {
                m_run_thread.detach();
            } else {
                m_run_thread.join();
            }
        }
        return;
    }
    m_state_cv.notify_all();
    // 强制阶段第一步：取消在途转发 + 打断阻塞读写。
    // - 先 cancel：RelayPipe::Run 挂在 m_stop_ctx 下，done_cv 立即醒来并
    //   ForceCloseAll，两个 Direction 线程才有机会 join；
    // - 再 Shutdown：卡在本地 Read / 写队列上的 worker 只有
    //   shutdown(SHUT_RDWR) 才能返回（TcpConn::Shutdown 幂等、任意线程可调）；
    // - 必须在 WaitWorkers 之前，否则等的是一个还在阻塞的 worker。
    if (m_stop_cancel) {
        m_stop_cancel();
    }
    {
        std::vector<TcpConn::Ptr> inflight;
        {
            std::lock_guard<std::mutex> lock(m_inflight_mutex);
            inflight.reserve(m_inflight_local.size());
            for (const auto& item : m_inflight_local) {
                inflight.push_back(item.second);
            }
        }
        // 锁外 shutdown：shutdown 是系统调用，持锁时可能挡住
        // UntrackInflight 的注销路径。
        for (const TcpConn::Ptr& conn : inflight) {
            conn->Shutdown();
        }
    }
    // 先置 stopping 再等待：此后 HandleOpen / raw 回调不再新建 detached
    // 线程，否则新线程会在 WaitWorkers 之后才登记，永远等不到。
    {
        std::lock_guard<std::mutex> lock(m_workers->mutex);
        m_workers->stopping = true;
    }
    m_workers->cv.notify_all();
    if (m_run_thread.joinable()) {
        if (m_run_thread.get_id() == std::this_thread::get_id()) {
            m_run_thread.detach();
        } else {
            m_run_thread.join();
        }
    }
    for (std::thread& thread : m_data_threads) {
        if (thread.joinable()) {
            if (thread.get_id() == std::this_thread::get_id()) {
                thread.detach();
            } else {
                thread.join();
            }
        }
    }
    m_data_threads.clear();
    (void)WaitWorkers(kStopTimeoutMs);
    // T-04：协程运行时最后停：上面已 shutdown 在途本地连接，协程读到 EOF /
    // ECANCELED 后自行退出；Stop() 再等协程收尾并 join worker 线程。
    if (m_fiber_runtime) {
        m_fiber_runtime->Stop();
        m_fiber_runtime.reset();
    }
    m_fiber_mode = false;
    // 与 RunOnce 一致：Stop 也不能清掉服务端分配的随机子域名，否则下次 Start
    // 会拿新名字、旧公网 URL 失效（A4 P1-2 的另一半）。
    std::string last_subdomain;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        last_subdomain = m_subdomain;
    }
    SetState(false, last_subdomain, {});
    if (m_metric_online != nullptr) {
        m_metric_online->Set(0);
    }
    // 停止即回收：嵌入式用法里 Stop() 之后进程还要跑别的业务，不能把几十 MB
    // arena 常驻留给宿主（T-08）。时机必须在这里——WaitWorkers 已经等所有
    // 转发线程退出，trim 不会和 worker 的 malloc 抢 arena 锁。
    ReleaseFreeHeap();
}

void TunnelClient::MaybeReleaseIdleHeap(std::int64_t now_ms) {
    if (m_idle_trim_ms <= 0) {
        return;
    }
    const std::int64_t last_stream =
        m_last_stream_ms.load(std::memory_order_relaxed);
    // 从未接过流：本进程没有大块分配，回收无意义（也避免每 200 ms 白跑）。
    if (last_stream == 0 || now_ms - last_stream < m_idle_trim_ms) {
        return;
    }
    const std::int64_t last_trim =
        m_last_trim_ms.load(std::memory_order_relaxed);
    if (last_trim != 0 && now_ms - last_trim < m_idle_trim_ms) {
        return;
    }
    // 有流在跑时 trim 只会与 worker 的 malloc 抢 arena 锁，且回收不掉正在
    // 使用的 chunk：只在 active == 0 时动手。锁只覆盖判断，trim 在锁外执行。
    {
        std::lock_guard<std::mutex> lock(m_workers->mutex);
        if (m_workers->active != 0) {
            return;
        }
    }
    m_last_trim_ms.store(now_ms, std::memory_order_relaxed);
    ReleaseFreeHeap();
}

bool TunnelClient::WaitWorkers(int timeout_ms) {
    const std::shared_ptr<WorkerRegistry> registry = m_workers;
    std::unique_lock<std::mutex> lock(registry->mutex);
    return registry->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [&registry] { return registry->active == 0; });
}

void TunnelClient::TrackInflight(const TcpConn::Ptr& conn) {
    if (!conn) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_inflight_mutex);
    m_inflight_local[conn.get()] = conn;
}

void TunnelClient::UntrackInflight(TcpConn* conn) {
    std::lock_guard<std::mutex> lock(m_inflight_mutex);
    m_inflight_local.erase(conn);
}

bool TunnelClient::WaitOnline(int timeout_ms) {
    std::unique_lock<std::mutex> lock(m_state_mutex);
    const bool notified = m_state_cv.wait_for(
        lock, std::chrono::milliseconds(std::max(0, timeout_ms)), [this] {
            return m_online.load(std::memory_order_acquire) ||
                   !m_running.load(std::memory_order_acquire) ||
                   m_fatal.load(std::memory_order_acquire);
        });
    // 谓词为真只说明「有结果了」：已停止 / 已 fatal 都不算上线成功。旧实现
    // 直接返回谓词，fatal 会被误报成 WaitOnline=true（P1-01 复现时 TestAuth
    // 的 !WaitOnline 断言实测失败）。
    return notified && m_online.load(std::memory_order_acquire);
}

std::string TunnelClient::public_url() const {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_public_url;
}

std::string TunnelClient::subdomain() const {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_subdomain;
}

TunnelClientStats TunnelClient::Stats() const {
    TunnelClientStats stats;
    stats.online = m_online.load(std::memory_order_acquire);
    stats.reconnects = m_reconnects.load(std::memory_order_relaxed);
    stats.streams_total = m_streams_total.load(std::memory_order_relaxed);
    stats.streams_rejected =
        m_streams_rejected.load(std::memory_order_relaxed);
    stats.bytes_in = m_bytes_in.load(std::memory_order_relaxed);
    stats.bytes_out = m_bytes_out.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        stats.subdomain = m_subdomain;
        stats.public_url = m_public_url;
    }
    return stats;
}

void TunnelClient::set_event_handler(EventHandler handler) {
    std::lock_guard<std::mutex> lock(m_event_mutex);
    m_event_handler = std::move(handler);
}

void TunnelClient::Emit(const std::string& message) const {
    EventHandler handler;
    {
        std::lock_guard<std::mutex> lock(m_event_mutex);
        handler = m_event_handler;
    }
    if (handler) {
        handler(message);
    }
}

void TunnelClient::SetState(bool online_now, const std::string& subdomain,
                            const std::string& url) {
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_subdomain = subdomain;
        m_public_url = url;
        m_online.store(online_now, std::memory_order_release);
    }
    m_state_cv.notify_all();
}

bento::Backoff TunnelClient::MakeBackoff() const {
    bento::Backoff::Config config;
    config.base_ms = static_cast<std::uint32_t>(
        std::max(100, m_config.reconnect_min_ms));
    config.max_ms = static_cast<std::uint32_t>(
        std::max(m_config.reconnect_min_ms, m_config.reconnect_max_ms));
    config.jitter_ratio = m_config.reconnect_jitter;
    return bento::Backoff(config);
}

bool TunnelClient::ConnectAndRegister(bool data_role,
                                      MuxSession::Ptr* session_out,
                                      HelloAck* ack_out, std::string* err,
                                      std::uint32_t raw_stream_id) {
    std::string dial_error;
    TcpConn::Ptr conn = TcpConn::Dial(
        m_config.server_host, m_config.server_port,
        std::max(100, m_config.dial_timeout_ms), &dial_error);
    if (!conn) {
        if (err != nullptr) {
            *err = "dial " + m_config.server_host + ":" +
                   std::to_string(m_config.server_port) + ": " + dial_error;
        }
        return false;
    }

    // 1) 服务端总是先发 16B 挑战：全零 = 不鉴权；否则用 PSK 回 AEAD tag。
    FrameReader reader(conn, m_config.with_checksum);
    frame::Frame frame;
    std::string read_error;
    if (!reader.Next(5000, &frame, &read_error) ||
        static_cast<FrameType>(frame.type) != FrameType::kChallenge) {
        if (err != nullptr) {
            *err = "challenge: " + read_error;
        }
        conn->Shutdown();
        return false;
    }
    std::uint8_t challenge[kChallengeBytes] = {};
    if (!DecodeChallenge(frame.payload.data(), frame.payload.size(), challenge)) {
        if (err != nullptr) {
            *err = "malformed challenge";
        }
        conn->Shutdown();
        return false;
    }
    bool requires_auth = false;
    for (std::size_t index = 0; index < kChallengeBytes; ++index) {
        if (challenge[index] != 0) {
            requires_auth = true;
            break;
        }
    }
    std::uint8_t tag[kAuthTagBytes] = {};
    if (requires_auth) {
        if (!m_auth_required) {
            if (err != nullptr) {
                *err = "server requires --token";
            }
            conn->Shutdown();
            return false;
        }
        if (!ComputeAuthTag(m_psk, challenge, tag)) {
            if (err != nullptr) {
                *err = "compute auth tag failed";
            }
            conn->Shutdown();
            return false;
        }
    }
    if (!WriteFrame(conn, m_config.with_checksum, FrameType::kAuth,
                    EncodeAuth(tag))) {
        if (err != nullptr) {
            *err = "send auth failed";
        }
        conn->Shutdown();
        return false;
    }

    // 2) HELLO（数据连接额外置 kHelloFlagDataConnection）。
    MuxConfig mux_config;
    mux_config.recv_queue_cap = m_config.recv_queue_cap;
    mux_config.idle_timeout_ms = m_config.idle_timeout_ms;
    mux_config.ping_interval_ms = m_config.ping_interval_ms;
    mux_config.with_checksum = m_config.with_checksum;
    MuxSession::Ptr session = MuxSession::Create(conn, mux_config);
    if (!session) {
        conn->Shutdown();
        return false;
    }
    Hello hello;
    hello.version = kProtocolVersion;
    hello.flags = data_role ? kHelloFlagDataConnection : 0U;
    if (raw_stream_id != 0) {
        hello.flags |= kHelloFlagRawStream;
    }
    const std::string active_subdomain = subdomain();
    hello.subdomain = active_subdomain.empty() ? m_config.subdomain
                                              : active_subdomain;
    hello.local_port = m_config.local_port;
    // 数据连接回传 token+subdomain 派生的 session id：服务端据此绑定到注册
    // 同一条子域的控制连接，防止只凭子域名挂载数据连接（P0「子域顶替」）。
    // 控制连接默认**不再发送明文 token**（v2）：鉴权已由 kChallenge/kAuth
    // 的 PSK 应答完成，HELLO.token 在控制连接上不参与判定（server.cpp 只在
    // 数据连接分支比对）。只有旧服务端才需要 `GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1`
    // 回退明文。
    if (data_role && !LegacyDataTokenEnabled()) {
        hello.token = DeriveDataSessionId(m_config.token, hello.subdomain);
    } else if (data_role || LegacyControlTokenEnabled()) {
        hello.token = m_config.token;
    }
    std::vector<std::uint8_t> payload;
    ErrorPtr encode_error;
    if (!EncodeHello(hello, &payload, &encode_error) ||
        !session->SendPayload(FrameType::kHello, payload)) {
        if (err != nullptr) {
            *err = "send HELLO failed: " + ErrorMessage(encode_error);
        }
        session->Stop();
        return false;
    }
    session->set_on_raw_open([this](std::uint32_t stream_id,
                                    const std::string& peer_ip) {
        (void)peer_ip;
        if (!RawStreamEnabledFromEnv() ||
            !m_running.load(std::memory_order_acquire)) {
            return;
        }
        // 先登记再起线程：Stop() 通过记账块等待转发线程退出，若建连阶段
        // 不计入，Stop() 返回后 detach 线程仍会访问已析构的 this。
        const std::shared_ptr<WorkerRegistry> registry = m_workers;
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            if (registry->stopping) {
                return;
            }
            ++registry->active;
        }
        try {
            // 递减与 notify 同在锁内：等待方看到 active == 0 时，本线程对
            // cv 的访问必然已经结束（否则析构会与 broadcast 竞争）。
            std::thread([this, registry, stream_id] {
                RelayRawStream(stream_id);
                std::lock_guard<std::mutex> lock(registry->mutex);
                --registry->active;
                registry->cv.notify_all();
            }).detach();
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(registry->mutex);
                --registry->active;
            }
            registry->cv.notify_all();
            Emit("[tunnel] raw 流线程启动失败");
        }
    });
    HelloAck ack;
    if (raw_stream_id != 0) {
        // per-stream 裸 TCP：先发绑定帧，再同步等 HELLO_ACK；**不** Start
        // MuxSession，否则心跳 PING 会混进裸字节流。
        std::vector<std::uint8_t> bind_payload(4);
        for (std::size_t index = 0; index < 4U; ++index) {
            bind_payload[index] = static_cast<std::uint8_t>(
                (raw_stream_id >> (index * 8U)) & 0xFFU);
        }
        if (!WriteFrame(conn, m_config.with_checksum, FrameType::kRawBind,
                        bind_payload)) {
            if (err != nullptr) {
                *err = "send RAW_BIND failed";
            }
            session->Stop();
            return false;
        }
        // 必须用 NextExact：服务端在 ACK 之后立刻把 HTTP 请求头写进这条
        // 连接，Next() 的 8 KiB 预读会把请求头吞进 FrameCodec 缓冲并丢弃。
        if (!reader.NextExact(m_config.hello_timeout_ms, &frame, &read_error) ||
            static_cast<FrameType>(frame.type) != FrameType::kHelloAck ||
            !DecodeHelloAck(frame.payload.data(), frame.payload.size(), &ack,
                            nullptr)) {
            if (err != nullptr) {
                *err = "wait HELLO_ACK failed: " + read_error;
            }
            session->Stop();
            return false;
        }
    } else {
        ErrorPtr start_error;
        if (!session->Start(
                [this](MuxStream::Ptr stream) { HandleOpen(stream); },
                &start_error)) {
            if (err != nullptr) {
                *err = "start session failed: " + ErrorMessage(start_error);
            }
            session->Stop();
            return false;
        }
        if (!session->WaitHelloAck(m_config.hello_timeout_ms, &ack)) {
            if (err != nullptr) {
                *err = "wait HELLO_ACK failed";
            }
            session->Stop();
            return false;
        }
    }
    if (ack_out != nullptr) {
        *ack_out = ack;
    }
    if (ack.status != Status::kOk) {
        if (err != nullptr) {
            *err = std::string("rejected: ") + StatusName(ack.status) + " " +
                   ack.message;
        }
        // 判定「不可重试」：
        //   - Unauthorized / BadVersion：控制面、数据面都不会自愈；
        //   - 控制面的 kRejected（子域名非法/无法分配）：同样是确定性失败；
        //   - 数据面的 kRejected 是「unknown tunnel」竞态（控制连接刚换代、
        //     服务端还没登记），DataLoop 必须退避重试，不能跟着 fatal；
        //   - kServerShutdown 表示服务端换进程，属于可重试。
        const bool fatal =
            ack.status == Status::kUnauthorized ||
            ack.status == Status::kBadVersion ||
            (!data_role && ack.status == Status::kRejected);
        if (fatal) {
            Emit("[tunnel] 服务端拒绝注册（" +
                 std::string(StatusName(ack.status)) + "）: " + ack.message);
            // 只置 fatal 标志并唤醒等待者；**不能**动 m_running——那会让
            // Stop() 误判「已停止」而跳过 join，析构 joinable thread 即
            // std::terminate（P1-01 core dump 根因）。
            m_fatal.store(true, std::memory_order_release);
            m_state_cv.notify_all();
        }
        session->Stop();
        return false;
    }
    *session_out = session;
    return true;
}

void TunnelClient::StartDataConnections() {
    if (m_config.data_conns <= 0) {
        return;
    }
    bool expected = false;
    if (!m_data_started.compare_exchange_strong(expected, true)) {
        return;
    }
    for (int index = 0; index < m_config.data_conns; ++index) {
        try {
            m_data_threads.emplace_back([this] { DataLoop(); });
        } catch (...) {
            Emit("[tunnel] 数据连接线程启动失败");
        }
    }
    Emit("[tunnel] 数据连接数: " + std::to_string(m_config.data_conns));
}

void TunnelClient::DataLoop() {
    bento::Backoff backoff = MakeBackoff();
    while (m_running.load(std::memory_order_acquire) &&
           !m_fatal.load(std::memory_order_acquire)) {
        MuxSession::Ptr session;
        HelloAck ack;
        std::string error;
        if (!ConnectAndRegister(true, &session, &ack, &error)) {
            if (!m_running.load(std::memory_order_acquire) ||
                m_fatal.load(std::memory_order_acquire)) {
                return;
            }
            Emit("[tunnel] 数据连接重试: " + error);
            std::unique_lock<std::mutex> lock(m_state_mutex);
            m_state_cv.wait_for(lock,
                                std::chrono::milliseconds(backoff.Next()),
                                [this] {
                                    return !m_running.load(
                                               std::memory_order_acquire) ||
                                           m_fatal.load(
                                               std::memory_order_acquire);
                                });
            continue;
        }
        backoff.Reset();
        const std::uint64_t generation = m_generation.load();
        while (session->alive() && m_running.load() &&
               !m_fatal.load() && m_generation.load() == generation) {
            std::unique_lock<std::mutex> lock(m_state_mutex);
            m_state_cv.wait_for(lock, std::chrono::milliseconds(200),
                                [this] {
                                    return !m_running.load(
                                               std::memory_order_acquire) ||
                                           m_fatal.load(
                                               std::memory_order_acquire);
                                });
        }
        session->Shutdown("data connection rebind");
        session->Stop();
        // 控制连接换代后给新隧道注册留一点时间，避免立刻打回 unknown tunnel。
        std::unique_lock<std::mutex> lock(m_state_mutex);
        m_state_cv.wait_for(lock, std::chrono::milliseconds(300),
                            [this] {
                                return !m_running.load(std::memory_order_acquire) ||
                                       m_fatal.load(std::memory_order_acquire);
                            });
    }
}

void TunnelClient::RunLoop() {
    bento::Backoff backoff = MakeBackoff();
    bool ever_online = false;
    while (m_running.load(std::memory_order_acquire) &&
           !m_fatal.load(std::memory_order_acquire)) {
        const bool registered = RunOnce();
        m_generation.fetch_add(1, std::memory_order_relaxed);
        if (!m_running.load(std::memory_order_acquire) ||
            m_fatal.load(std::memory_order_acquire)) {
            break;
        }
        std::uint32_t delay_ms = 0;
        if (server_draining()) {
            // 服务端优雅关闭/重启（GOAWAY）：对端只是要换进程，重新监听后会
            // 再次接受注册，所以这里必须退避重连；原实现直接 break，一次
            // systemctl restart 就会让 client 变成不下线的僵尸（公网 404）。
            m_server_draining.store(false, std::memory_order_release);
            delay_ms = backoff.Next();
            if (m_metric_reconnects != nullptr) {
                m_metric_reconnects->Inc();
            }
            Emit("[tunnel] 服务端 GOAWAY（重启/关闭），退避 " +
                 std::to_string(delay_ms) + " ms 后重连");
        } else if (registered) {
            ever_online = true;
            backoff.Reset();
            delay_ms = 200;
            if (m_metric_reconnects != nullptr) {
                m_metric_reconnects->Inc();
            }
            Emit("[tunnel] 控制连接断开，准备重连");
        } else {
            delay_ms = backoff.Next();
            if (ever_online) {
                if (m_metric_reconnects != nullptr) {
                    m_metric_reconnects->Inc();
                }
                Emit("[tunnel] 重连失败，退避 " + std::to_string(delay_ms) +
                     " ms");
            } else {
                Emit("[tunnel] 连接失败，退避 " + std::to_string(delay_ms) +
                     " ms");
            }
        }
        std::unique_lock<std::mutex> lock(m_state_mutex);
        m_state_cv.wait_for(lock, std::chrono::milliseconds(delay_ms),
                            [this] {
                                return !m_running.load(std::memory_order_acquire) ||
                                       m_fatal.load(std::memory_order_acquire);
                            });
    }
    SetState(false, {}, {});
}

bool TunnelClient::RunOnce() {
    MuxSession::Ptr session;
    HelloAck ack;
    std::string error;
    if (!ConnectAndRegister(false, &session, &ack, &error)) {
        Emit("[tunnel] 连接失败: " + error);
        return false;
    }
    SetState(true, ack.subdomain, ack.public_url);
    if (m_metric_online != nullptr) {
        m_metric_online->Set(1);
    }
    Emit("[tunnel] 已上线: " + ack.public_url + "  →  " + m_config.local_host +
         ":" + std::to_string(m_config.local_port));
    StartDataConnections();

    while (session->alive() && m_running.load(std::memory_order_acquire) &&
           !m_fatal.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(m_state_mutex);
        m_state_cv.wait_for(lock, std::chrono::milliseconds(200),
                            [this] {
                                return !m_running.load(std::memory_order_acquire) ||
                                       m_fatal.load(std::memory_order_acquire);
                            });
        // 每 200 ms 醒一次正好当空闲回收的节拍：没有在途流且空闲够久时，
        // 把 arena 里 free 的页还给内核（T-08）。
        MaybeReleaseIdleHeap(SteadyNowMs());
        if (session->draining()) {
            m_server_draining.store(true, std::memory_order_release);
        }
    }
    if (session->alive()) {
        session->Shutdown("client stopping");
    }
    m_bytes_in.fetch_add(session->bytes_in(), std::memory_order_relaxed);
    m_bytes_out.fetch_add(session->bytes_out(), std::memory_order_relaxed);
    session->Stop();
    if (m_metric_online != nullptr) {
        m_metric_online->Set(0);
    }
    // 断线重连必须沿用服务端上次分配的子域名：旧实现 SetState(false,{}, {}) 会
    // 清空 m_subdomain，重连时回退到 config.subdomain（可能为空）→ 服务端重新
    // 随机分配 → 公网 URL 变化、旧 URL 失效（A4 P1-2）。
    std::string last_subdomain;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        last_subdomain = m_subdomain;
    }
    SetState(false, last_subdomain, {});
    return true;
}

bool TunnelClient::SpawnTask(std::function<void()> task) {
    if (m_fiber_mode && m_fiber_runtime) {
        return m_fiber_runtime->Spawn(std::move(task));
    }
    try {
        std::thread(std::move(task)).detach();
        return true;
    } catch (...) {
        return false;
    }
}

void TunnelClient::HandleOpen(const MuxStream::Ptr& stream) {
    if (!stream) {
        return;
    }
    // 记录流活动时间：空闲回收只认「最后一条 OPEN 之后又过了 idle 阈值」，
    // 放在最前面（含 503 拒绝路径）以保证持续有流时永远不 trim。
    m_last_stream_ms.store(SteadyNowMs(), std::memory_order_relaxed);
    const std::shared_ptr<WorkerRegistry> registry = m_workers;
    std::size_t active = 0;
    bool stopping = false;
    {
        std::lock_guard<std::mutex> lock(registry->mutex);
        active = registry->active;
        stopping = registry->stopping;
    }
    if (stopping || active >= m_config.max_local_streams) {
        // 拒绝路径同样不能在接收线程里同步写：对端不读时 `Write` 会一直阻塞
        // 到 30 s 写超时，把同一条控制连接上其它流的数据面一起拖死。
        // - 停止中：直接关流（`Close` 现在只入队 CLOSE 帧，不碰网络）；
        // - 超限：**一律**回 503 再关流，不再有「硬上限后直接 Close()」。
        //   旧实现超过 `max_local_streams + 32` 就关流，浏览器收到 TCP RST
        //   （RemoteDisconnected），既不是可重试的 503，也没有日志/指标
        //   （T-02：默认配置 300 并发 164/300 被重置）。拒绝线程数由 mux 层
        //   `max_streams` 兜底：每会话最多同时存在 max_streams 条 OPEN，
        //   拒绝线程只写一个小响应就退出，不会无限堆积。
        if (stopping) {
            (void)stream->Close();
            return;
        }
        const std::uint64_t rejected =
            m_streams_rejected.fetch_add(1, std::memory_order_relaxed) + 1;
        if (m_metric_rejected != nullptr) {
            m_metric_rejected->Inc();
        }
        // 日志限速：首个 + 每 256 个记一次。逐条打日志会把接收线程拖慢
        // （log sink 同步写），但完全不记又会让运维没有线索。
        if (rejected == 1 || rejected % 256 == 0) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "client stream limit reached, replying 503: limit="
                << m_config.max_local_streams << " active=" << active
                << " rejected_total=" << rejected;
        }
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            ++registry->active;
        }
        // T-04：协程模式下拒绝路径同样不阻塞接收线程，只是不再占一条线程。
        // task 只捕获 registry（shared_ptr）与 stream，不碰 `this`：即使
        // Stop 已经返回、客户端开始析构也不会悬垂。
        const auto reject_task = [registry, stream] {
            const std::string response = LocalErrorResponse(
                503, "Service Unavailable", "too many concurrent streams");
            (void)stream->Write(response.data(), response.size());
            // 不能立刻 Close：CLOSE 走独立的控制帧队列，服务端可能先
            // 收到 CLOSE（把它从流表 erase）再收到 503，DATA 因找不到
            // stream_id 被丢，浏览器只看到空响应——实测 300 并发超限
            // 172 个里只有 19 个拿到 503。写完 503 后等对端读完并关闭
            // （浏览器按 `Connection: close` 关闭 → 服务端发 CLOSE），
            // 最多等 200 ms 后兜底 Close，避免对端不守约时流悬挂。
            constexpr int kRejectDrainMs = 200;
            for (int elapsed_ms = 0;
                 elapsed_ms < kRejectDrainMs && !stream->peer_closed();
                 elapsed_ms += 5) {
                detail::FiberRuntime::Sleep(5);
            }
            (void)stream->Close();
            std::lock_guard<std::mutex> lock(registry->mutex);
            --registry->active;
            registry->cv.notify_all();
        };
        if (!SpawnTask(reject_task)) {
            // 投递失败是真正的资源耗尽：已无法异步写响应，只能关流，
            // 但必须留下日志（旧实现静默丢弃，运维没有任何线索）。
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "cannot spawn 503 worker (thread creation failed), "
                   "closing stream directly";
            {
                std::lock_guard<std::mutex> lock(registry->mutex);
                --registry->active;
            }
            registry->cv.notify_all();
            (void)stream->Close();
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(registry->mutex);
        ++registry->active;
    }
    m_streams_total.fetch_add(1, std::memory_order_relaxed);
    if (m_metric_streams != nullptr) {
        m_metric_streams->Inc();
    }
    // 递减与 notify 同在锁内：等待方看到 active == 0 时，本 worker 对 cv
    // 的访问必然已经结束（否则析构会与 broadcast 竞争）。
    if (!SpawnTask([this, registry, stream] {
            RelayLocal(stream);
            std::lock_guard<std::mutex> lock(registry->mutex);
            --registry->active;
            registry->cv.notify_all();
        })) {
        {
            std::lock_guard<std::mutex> lock(registry->mutex);
            --registry->active;
        }
        registry->cv.notify_all();
        (void)stream->Close();
    }
}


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


void TunnelClient::RelayLocal(const MuxStream::Ptr& stream) {
    std::string error;
    // T-04：协程里用非阻塞 connect + 协程等待（`TcpConn::Dial` 的阻塞 poll
    // 会在本地 accept 队列满时卡住整条 worker）。
    TcpConn::Ptr local = detail::FiberDial(
        m_config.local_host, m_config.local_port,
        std::max(100, m_config.dial_timeout_ms), &error);
    if (!local) {
        const std::string response = LocalErrorResponse(
            502, "Bad Gateway", "local service unreachable: " + error);
        (void)stream->Write(response.data(), response.size());
        (void)stream->Close();
        return;
    }
    // 在途登记：Stop() 会 Shutdown 它，打断卡在本地 Read / 写队列上的
    // relay；RAII 守卫保证任何返回路径都注销（否则 Stop() 会一直持有
    // 一条已结束连接的 shared_ptr）。
    struct InflightGuard {
        TunnelClient* client;
        TcpConn* conn;
        ~InflightGuard() { client->UntrackInflight(conn); }
    } inflight_guard{this, local.get()};
    TrackInflight(local);
    // 注意方向语义：本地服务发完响应就会 FIN（HTTP/1.0 或 Connection: close），
    // 但此时响应字节可能还排在 RelayPipe 的队列里。若在「读到本地 EOF」时立刻
    // 关闭隧道流，CLOSE 帧会先于剩余 DATA 到达服务端，响应体被截断。因此
    // **本地侧 EOF 不传播**：让服务端在公网侧读到 EOF（浏览器收到完整响应后
    // 关闭连接）再关闭隧道流，本端随隧道流 EOF 一起收尾。
    // T-04：协程上下文里用 FiberSocketStream / MuxFiberStream（等待时让出
    // worker）；线程模式（TLS / Windows）保持原适配器。
    const bool fiber_mode = m_fiber_mode && detail::FiberRuntime::InFiber();
    std::unique_ptr<SocketStream> local_stream_thread;
    std::unique_ptr<detail::FiberSocketStream> local_stream_fiber;
    relay::Stream* local_base = nullptr;
    if (fiber_mode) {
        local_stream_fiber.reset(new detail::FiberSocketStream(local, 1000));
        local_base = local_stream_fiber.get();
    } else {
        local_stream_thread.reset(new SocketStream(local, 1000));
        local_base = local_stream_thread.get();
    }
    std::unique_ptr<detail::MuxFiberStream> mux_fiber;
    relay::Stream* tunnel_stream = stream.get();
    if (fiber_mode) {
        mux_fiber.reset(new detail::MuxFiberStream(stream));
        tunnel_stream = mux_fiber.get();
    }
    // 半关闭接线（C40）：本地源端读到 EOF 时只把 EOF 传播为隧道流的
    // **写半关闭**（SHUT_WR / CLOSE(kWriteShutdown)），不再全关隧道流；
    // 反方向（隧道 -> 本地）同理对本地 socket 做写半关闭，让本地服务仍能
    // 回写响应。两个 HalfCloseLink 各自等待「已读字节全部写入目的端」后
    // 再传播，避免 CLOSE 超过排队中的 DATA 把响应截断。
    HalfCloseLink local_to_tunnel;
    local_to_tunnel.shutdown_write = [stream] {
        (void)stream->ShutdownWrite();
    };
    HalfCloseLink tunnel_to_local;
    tunnel_to_local.shutdown_write = [local] { local->ShutdownWrite(); };
    // FiberRelay 在每方向读到 EOF 后会对目的端调用 Close()；协程模式下
    // 把该调用降级为写半关闭（见 HalfCloseTap 的注释）。
    const bool half_close_on_eof = fiber_mode;
    HalfCloseTap local_tap(local_base, &local_to_tunnel, &tunnel_to_local,
                           half_close_on_eof);
    HalfCloseTap tunnel_tap(tunnel_stream, &tunnel_to_local, &local_to_tunnel,
                            half_close_on_eof);
    relay::PipeConfig pipe_config;
    // 合并写：与 server 侧同口径，单 chunk 256 KiB（MuxStream::Write 一次提交）。
    pipe_config.copy_buf = 256U * 1024U;
    pipe_config.queue_cap = 512U * 1024U;
    pipe_config.write_timeout = std::chrono::milliseconds(30000);
    if (fiber_mode) {
        // T-04：每方向一份 32 KiB 缓冲（256 KiB × 2 方向 × 1000 并发会把
        // 线程栈省下的内存全吃掉）。
        const std::size_t fiber_buf =
            std::min<std::size_t>(pipe_config.copy_buf, 32U * 1024U);
        if (!detail::FiberRelay(*m_fiber_runtime, &local_tap, &tunnel_tap,
                                fiber_buf, 30000)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "client fiber relay ended with error";
        }
    } else if (relay::SpliceEnabledFromEnv() &&
        relay::SplicePipe::Supported() && local_base->NativeFd() >= 0 &&
        stream->NativeFd() >= 0) {
        relay::SplicePipe splice_pipe(local_base->NativeFd(),
                                      stream->NativeFd());
        ErrorPtr splice_error;
        (void)splice_pipe.Run(m_stop_ctx, &splice_error);
    } else {
        relay::RelayPipe pipe(&local_tap, &tunnel_tap, pipe_config);
        ErrorPtr pipe_error;
        if (!pipe.Run(m_stop_ctx, &pipe_error)) {
            // 见 server.cpp 同处注释：数据面失败不能被丢。
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "client relay pipe ended: "
                << (pipe_error ? pipe_error->Message() : std::string("(null)"));
        }
    }
    (void)stream->Close();
    local->Shutdown();
}

void TunnelClient::RelayRawStream(std::uint32_t stream_id) {
    std::string error;
    MuxSession::Ptr session;
    HelloAck ack;
    if (!ConnectAndRegister(true, &session, &ack, &error, stream_id)) {
        Emit("[tunnel] raw 数据连接建立失败: " + error);
        return;
    }
    TcpConn::Ptr server_conn = session ? session->DetachConn() : nullptr;
    if (session) {
        session->Stop();
    }
    if (!server_conn) {
        return;
    }
    TcpConn::Ptr local = TcpConn::Dial(
        m_config.local_host, m_config.local_port,
        std::max(100, m_config.dial_timeout_ms), &error);
    if (!local) {
        Emit("[tunnel] raw 流本地拨号失败: " + error);
        server_conn->Shutdown();
        return;
    }
    // 两条都是内核 socket：Stop() 需要同时 Shutdown，splice 才会从阻塞
    // 的 splice/read 返回；RAII 守卫统一注销。
    struct InflightGuard {
        TunnelClient* client;
        TcpConn* server_conn;
        TcpConn* local_conn;
        ~InflightGuard() {
            client->UntrackInflight(server_conn);
            client->UntrackInflight(local_conn);
        }
    } inflight_guard{this, server_conn.get(), local.get()};
    TrackInflight(server_conn);
    TrackInflight(local);
    m_streams_total.fetch_add(1, std::memory_order_relaxed);
    if (m_metric_streams != nullptr) {
        m_metric_streams->Inc();
    }
    // 两端都是内核 socket：整条数据面只有 splice，没有用户态缓冲。
    // 见 server.cpp 同处注释：splice 不可用时必须回退到用户态中继，
    // 否则 Windows 上整条数据面是断的。
    if (relay::SplicePipe::Supported()) {
        relay::SplicePipe splice_pipe(server_conn->fd(), local->fd());
        // raw 流不建 MuxSession：会话级 idle_timeout 不生效，必须在这里兜底。
        // 看门狗只读 Stats() 的原子计数，不干扰 splice 数据面；超时后 Shutdown
        // 两端，让阻塞在 poll 的 splice 立刻返回（否则空闲连接永久占用线程与
        // 两个 socket，P2-06 raw 无空闲超时）。
        std::atomic<bool> relay_done{false};
        std::thread idle_watchdog([&] {
            const int idle_ms = std::max(100, m_config.idle_timeout_ms);
            auto last = splice_pipe.Stats();
            auto last_change = std::chrono::steady_clock::now();
            while (!relay_done.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (relay_done.load(std::memory_order_acquire)) {
                    return;
                }
                const relay::SpliceStats now = splice_pipe.Stats();
                if (now.a_to_b != last.a_to_b || now.b_to_a != last.b_to_a) {
                    last = now;
                    last_change = std::chrono::steady_clock::now();
                } else if (std::chrono::steady_clock::now() - last_change >
                           std::chrono::milliseconds(idle_ms)) {
                    Emit("[tunnel] raw 流空闲超过 " +
                         std::to_string(idle_ms) + " ms，关闭");
                    server_conn->Shutdown();
                    local->Shutdown();
                    return;
                }
            }
        });
        ErrorPtr splice_error;
        (void)splice_pipe.Run(m_stop_ctx, &splice_error);
        relay_done.store(true, std::memory_order_release);
        if (idle_watchdog.joinable()) {
            idle_watchdog.join();
        }
    } else {
        std::string relay_error;
        if (!RelayBytes(*server_conn, *local, &relay_error, m_config.idle_timeout_ms)) {
            // 数据面失败不能被丢（同 RelayPipe 分支）：Windows 上 relay 是
            // 唯一路径，静默失败只剩「空响应」，没有任何排障线索。
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("tunnel"))
                << "raw relay ended: " << relay_error;
        }
    }
    server_conn->Shutdown();
    local->Shutdown();
}


}  // namespace tunnel
}  // namespace go2cpp
