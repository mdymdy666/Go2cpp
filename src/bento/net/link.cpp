/**
 * @file link.cpp
 * @brief Bento UDP 链路层实现：socket、握手、心跳、超时、事件循环。
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include "go2cpp/bento/net/link.hpp"

#include "go2cpp/bento/net/platform_compat.hpp"
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/socket_compat.hpp"

#if defined(_WIN32)
// Windows 没有 <linux/errqueue.h>（ICMP 错误队列）、<sys/eventfd.h>（计数唤醒）
// 与 <unistd.h>（POSIX 进程/IO 原语）。对应的能力缺失逐个显式处理，**不用空
// 实现顶替**：
// - PMTUD：`ConfigurePathMtu` 返回 false 并写 `PlatformAbilityError` 文本
//   （kPlatformUnsupported），`Link::Open` 因此失败，而不是假装配置成功；
// - `eventfd`：收包线程模式需要「可被 poll 的唤醒对象」；Windows 的
//   `CreateEvent` 是 HANDLE、`WSAPoll` 只接受 socket，二者不能互操作。
//   这里显式退回单线程轮询（`ReceiveOnce` 已有的无线程分支），并告警一次；
// - `recvmmsg`：`RecvBatch` 退化为逐包 `recvfrom`（数据报边界语义一致，只是
//   少了单次系统调用的批量），不是伪造的批量能力。
#include "go2cpp/error/error.hpp"
#include <process.h>  // _getpid：Windows 的 getpid 等价物。
#else
#include <linux/errqueue.h>
#include <sys/eventfd.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <unordered_map>
#include <sstream>
#include <utility>

#include "go2cpp/network/endian.hpp"
#include "go2cpp/platform/socket_option.hpp"

namespace go2cpp::bento {
namespace {

// ---------------------------------------------------------------------------
// 平台原语：只覆盖「Windows 与 POSIX 的系统调用/常量名不同」，不改语义。
// 每一处 Linux 分支都与改动前逐字等价；Windows 分支的语义差异写在注释里。
// 说明：`UdpSocket::m_fd` 是 `SocketHandle`（link.hpp）：Windows 为
// 64 位 `uintptr_t`、POSIX 为 `int`。系统调用一律经 `ToNative()` 转
// 原生句柄，有效性判断一律用 `IsValidSocket()`，不再把句柄塞回 int。
// ---------------------------------------------------------------------------

#if defined(_WIN32)
/// @brief 关闭 socket：Windows 的 SOCKET 只能由 closesocket 释放。
/// @note `::close` 对 socket 在 Winsock 上未定义；POSIX 的 close 对 fd 通用。
void CloseSocketFd(SocketHandle fd) noexcept {
    if (IsValidSocket(fd)) {
        (void)::closesocket(ToNative(fd));
    }
}

/// @brief 确保 Winsock 2.2 已初始化（进程级一次）。
/// @param error [out] 失败文本；可为 nullptr。
/// @return true=可用；false=WSAStartup 失败（所有 socket 调用都会失败）。
bool EnsureWinsockReady(std::string* error) {
    // 统一到 platform 的进程级初始化（WSAStartup + timeBeginPeriod(1)）。
    // 不能只 WSAStartup：Windows 默认定时器粒度 15.6ms，会让本文件
    // UdpSocket::WaitReadable(timeout_ms=1/5) 实际等 15.5ms（实测 p50），
    // 上层 PeerHub::RunOnce(5)/测试 Client::PumpFor(1) 的等待被放大 15 倍。
    // 依据与平台层一致：Go 1.4 runtime/os_windows.c:135 的 timeBeginPeriod(1)。
    if (::go2cpp::platform::EnsureWinsockOnce()) {
        return true;
    }
    if (error != nullptr) {
        *error = "WSAStartup 失败（platform::EnsureWinsockOnce）";
    }
    return false;
}

/// @brief 最近一次 socket 错误：Winsock 的错误码不在 errno 里。
int SocketLastError() noexcept { return ::WSAGetLastError(); }
bool IsInterrupted(int error) noexcept { return error == WSAEINTR; }
bool IsWouldBlock(int error) noexcept { return error == WSAEWOULDBLOCK; }
bool IsMessageTooLong(int error) noexcept { return error == WSAEMSGSIZE; }

/// @brief socket 错误码转文本（Winsock 用 FormatMessage，POSIX 用 strerror）。
std::string SocketErrorText(int error) {
    char buffer[256] = {};
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        static_cast<DWORD>(error), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buffer,
        static_cast<DWORD>(sizeof(buffer)), nullptr);
    if (length == 0) {
        return "WSA error " + std::to_string(error);
    }
    std::string text(buffer, length);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) {
        text.pop_back();
    }
    return text;
}

/// @brief 构造平台能力缺失文本：`ENOTSUP: platform ability '...' unsupported: ...`。
/// @details 与 udp_batch.cpp 的 `SetPlatformUnsupported` 同一格式，调用方按
///          `ENOTSUP` 前缀或 `kPlatformUnsupported` 分类，不会误判为临时 IO 错误。
void SetPlatformUnsupported(std::string* error, const char* ability, const char* detail) {
    const go2cpp::error::ErrorPtr unsupported =
        go2cpp::error::PlatformAbilityError(ability, detail);
    if (error != nullptr) {
        *error = "ENOTSUP: " + unsupported->Message();
    }
}

/// @brief 进程 ID（会话随机种子的熵来源之一）。
std::uint64_t ProcessId() noexcept { return static_cast<std::uint64_t>(::_getpid()); }
#else
void CloseSocketFd(SocketHandle fd) noexcept {
    if (IsValidSocket(fd)) {
        ::close(ToNative(fd));
    }
}
bool EnsureWinsockReady(std::string* /*error*/) { return true; }
int SocketLastError() noexcept { return errno; }
bool IsInterrupted(int error) noexcept { return error == EINTR; }
bool IsWouldBlock(int error) noexcept { return error == EAGAIN || error == EWOULDBLOCK; }
bool IsMessageTooLong(int error) noexcept { return error == EMSGSIZE; }
std::string SocketErrorText(int error) { return std::strerror(error); }
std::uint64_t ProcessId() noexcept { return static_cast<std::uint64_t>(::getpid()); }
#endif

/// 路径 MTU 的安全下限（RFC 791 最小重组缓冲 576B）。
constexpr std::uint32_t kMinPathMtu = 576;
/// PMTUD 每档递增步长（UDP 载荷字节）。
constexpr std::uint32_t kPmtudStepBytes = 100;

/// HELLO / HELLO_ACK 载荷 magic：'B' 'E' 'N' 'T'。
bool IsHelloMagic(const std::uint8_t* payload) noexcept {
    return payload != nullptr && payload[0] == 'B' && payload[1] == 'E' && payload[2] == 'N' &&
           payload[3] == 'T';
}

void WriteU32(std::uint8_t* out, std::uint32_t value) noexcept {
    go2cpp::net::WriteBE32(out, value);
}

std::uint32_t ReadU32(const std::uint8_t* in) noexcept {
    return go2cpp::net::ReadBE32(in);
}

void WriteU64(std::uint8_t* out, std::uint64_t value) noexcept {
    go2cpp::net::WriteBE64(out, value);
}

std::uint64_t ReadU64(const std::uint8_t* in) noexcept {
    return go2cpp::net::ReadBE64(in);
}

/// 生成非零 32 位随机数（握手 wire seq，避免跨连接 nonce 复用）。
std::uint32_t RandomNonZeroU32() {
    std::uint8_t raw[4] = {};
    SecureRandomBytes(raw, sizeof(raw));
    const std::uint32_t value = (static_cast<std::uint32_t>(raw[0]) << 24) |
                                (static_cast<std::uint32_t>(raw[1]) << 16) |
                                (static_cast<std::uint32_t>(raw[2]) << 8) |
                                static_cast<std::uint32_t>(raw[3]);
    return value == 0 ? 1U : value;
}

/// 握手时间戳使用墙钟（跨进程可比）；steady_clock 的 epoch 不保证一致。
std::uint64_t WallClockMs() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

/// 写入 HELLO/HELLO_ACK 载荷（magic + session + conn_id [+ caps]）。
/// @param caps 能力位；0 表示只写 12B 旧格式（不协商扩展），非 0 时追加
///             2B 大端 caps 并写满 14B。旧端按 payload_bytes >= 12 解析并
///             忽略尾部，因此追加字节对旧端安全。
/// @return 实际写入字节数（kHelloBaseBytes 或 kHelloCapsBytes）。
std::size_t MakeHelloPayload(std::uint32_t session, std::uint32_t conn_id, std::uint16_t caps,
                             std::uint8_t* out) noexcept {
    out[0] = 'B';
    out[1] = 'E';
    out[2] = 'N';
    out[3] = 'T';
    WriteU32(out + 4, session);
    WriteU32(out + 8, conn_id);
    if (caps == 0) {
        return kHelloBaseBytes;
    }
    out[12] = static_cast<std::uint8_t>(caps >> 8);
    out[13] = static_cast<std::uint8_t>(caps);
    return kHelloCapsBytes;
}

/// 从 HELLO/HELLO_ACK 载荷读取能力位；旧格式（< 14B）视为 0（不支持）。
std::uint16_t ReadHelloCaps(const std::uint8_t* payload, std::size_t bytes) noexcept {
    if (payload == nullptr || bytes < kHelloCapsBytes) {
        return 0;
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(payload[12]) << 8) |
                                      static_cast<std::uint16_t>(payload[13]));
}

/// 0-RTT 恢复时“下一个 wire seq”。窗口未初始化表示尚未收到任何帧。
std::uint32_t NextWireSeq(const ReplayWindow& window) noexcept {
    if (!window.initialized()) {
        return 1;
    }
    const std::uint32_t next = window.highest() + 1;
    return next == 0 ? 1 : next;
}

/// X25519 公钥是否全零：全零表示对端不提供公钥，应回退纯 PSK。
bool IsZeroX25519Key(const std::uint8_t key[kX25519KeyBytes]) noexcept {
    std::uint8_t accumulator = 0;
    for (std::size_t i = 0; i < kX25519KeyBytes; ++i) {
        accumulator = static_cast<std::uint8_t>(accumulator | key[i]);
    }
    return accumulator == 0;
}

// ---------------------------------------------------------------------------
// 进程内 0-RTT 会话缓存（仅监听方角色）
// ---------------------------------------------------------------------------

/// 监听方在握手中保存的服务端会话快照。客户端 Resume 只需票据；
/// 监听方凭 conn_id 查此缓存即可在“服务端对象重建”后接受 0-RTT 首包。
struct CachedSession {
    std::uint32_t conn_id = 0;
    std::uint32_t session_id = 0;
    std::uint16_t local_port = 0;  ///< 监听方本地端口：避免不同监听实例串会话。
    std::uint8_t psk_fingerprint[8] = {};
    std::uint8_t client_nonce[kHandshakeNonceBytes] = {};
    std::uint8_t server_nonce[kHandshakeNonceBytes] = {};
    std::uint32_t server_next_wire_seq = 1;
    ReplayWindow client_rx_window;
    std::uint64_t expires_ms = 0;
};

std::mutex g_session_cache_mutex;
/// 键是 conn_id（uint32），用哈希表而不是红黑树：查询/插入都不需要比较键。
std::unordered_map<std::uint32_t, CachedSession> g_session_cache;
/// 上次全表清理的时间（毫秒，0 = 从未清理）；受 g_session_cache_mutex 保护。
std::uint64_t g_session_cache_last_purge_ms = 0;
/// 全表清理的最小间隔。会话缓存只用于「监听方对象重建后接受 0-RTT 首包」，
/// 过期条目多留不到 1 秒既无害（查询自己校验 expires_ms）也不影响正确性，
/// 却能把「每次握手 O(会话数)」的全表扫描降为每秒最多一次。
constexpr std::uint64_t kSessionCachePurgeIntervalMs = 1000;

/// 低频清理过期会话；调用方必须持 g_session_cache_mutex。
void PurgeExpiredSessionsLocked(std::uint64_t now_ms) {
    // 时钟回拨（now < last）时直接清理，避免差值下溢后长时间不清理。
    if (g_session_cache_last_purge_ms != 0 && now_ms >= g_session_cache_last_purge_ms &&
        now_ms - g_session_cache_last_purge_ms < kSessionCachePurgeIntervalMs) {
        return;
    }
    g_session_cache_last_purge_ms = now_ms;
    for (auto it = g_session_cache.begin(); it != g_session_cache.end();) {
        if (it->second.expires_ms <= now_ms) {
            it = g_session_cache.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace

const char* LinkStateName(LinkState state) noexcept {
    switch (state) {
        case LinkState::kIdle:
            return "IDLE";
        case LinkState::kConnecting:
            return "CONNECTING";
        case LinkState::kConnected:
            return "CONNECTED";
        case LinkState::kClosed:
            return "CLOSED";
        case LinkState::kTimedOut:
            return "TIMED_OUT";
    }
    return "UNKNOWN";
}

// ---------------------------------------------------------------------------
// UdpSocket
// ---------------------------------------------------------------------------

UdpSocket::~UdpSocket() {
    Close();
}

UdpSocket::UdpSocket(UdpSocket&& other) noexcept
    : m_fd(other.m_fd), m_local_port(other.m_local_port), m_family(other.m_family) {
    m_fd_cache.store(other.m_fd, std::memory_order_relaxed);
    other.m_fd = kInvalidSocket;
    other.m_fd_cache.store(kInvalidSocket, std::memory_order_relaxed);
    other.m_local_port = 0;
    other.m_family = AF_UNSPEC;
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        Close();
        m_fd = other.m_fd;
        m_fd_cache.store(other.m_fd, std::memory_order_relaxed);
        m_local_port = other.m_local_port;
        m_family = other.m_family;
        other.m_fd = kInvalidSocket;
        other.m_fd_cache.store(kInvalidSocket, std::memory_order_relaxed);
        other.m_local_port = 0;
        other.m_family = AF_UNSPEC;
    }
    return *this;
}

bool UdpSocket::Resolve(const std::string& address, std::uint16_t port, sockaddr_storage* out,
                        socklen_t* out_len, std::string* error) {
    // Windows 上 getaddrinfo 也依赖 WSAStartup：没有它，解析直接返回
    // WSANOTINITIALISED（10093），错误文本是「应用程序没有调用 WSAStartup」。
    // 必须在第一个 getaddrinfo 之前完成初始化。
    if (!EnsureWinsockReady(error)) {
        return false;
    }
    if (out == nullptr || out_len == nullptr) {
        if (error != nullptr) {
            *error = "null resolve output";
        }
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    const std::string service = std::to_string(port);
    addrinfo* result = nullptr;
    const int resolved = ::getaddrinfo(address.c_str(), service.c_str(), &hints, &result);
    if (resolved != 0 || result == nullptr) {
        if (error != nullptr) {
            *error = "resolve '" + address + "': " + ::gai_strerror(resolved);
        }
        if (result != nullptr) {
            ::freeaddrinfo(result);
        }
        return false;
    }
    std::memset(out, 0, sizeof(*out));
    std::memcpy(out, result->ai_addr, result->ai_addrlen);
    *out_len = static_cast<socklen_t>(result->ai_addrlen);
    ::freeaddrinfo(result);
    return true;
}

bool UdpSocket::ResolveIPv4(const std::string& address, std::uint16_t port, sockaddr_in* out,
                            std::string* error) {
    if (out == nullptr) {
        return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
        if (error != nullptr) {
            *error = "invalid IPv4 address: " + address;
        }
        return false;
    }
    *out = addr;
    return true;
}

bool UdpSocket::Open(const std::string& bind_address, std::uint16_t port, std::string* error,
                     bool reuse_port) {
    // Open 与 Close/迁移互斥；发送/接收持共享锁，不会被 Open 阻塞。
    std::unique_lock<std::shared_mutex> lifecycle(m_lifecycle);
    if (IsValidSocket(m_fd)) {
        if (error != nullptr) {
            *error = "socket already open";
        }
        return false;
    }
    const std::string address = bind_address.empty() ? "0.0.0.0" : bind_address;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;
    // 同上：Winsock 必须先初始化，否则 getaddrinfo 返回 10093。
    if (!EnsureWinsockReady(error)) {
        return false;
    }
    const std::string service = std::to_string(port);
    addrinfo* result = nullptr;
    const int resolved = ::getaddrinfo(address.c_str(), service.c_str(), &hints, &result);
    if (resolved != 0 || result == nullptr) {
        if (error != nullptr) {
            *error = "resolve bind '" + address + "': " + ::gai_strerror(resolved);
        }
        if (result != nullptr) {
            ::freeaddrinfo(result);
        }
        return false;
    }
    std::string last_error;
    for (addrinfo* entry = result; entry != nullptr; entry = entry->ai_next) {
#if defined(_WIN32)
        // Winsock 没有 socket(2) 的 SOCK_NONBLOCK/SOCK_CLOEXEC：创建后单独设
        // 非阻塞（Windows 句柄默认不可继承，close-on-exec 无需处理）。
        const SocketHandle fd =
            static_cast<SocketHandle>(
                ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol));
        if (!IsValidSocket(fd)) {
            last_error = "socket: " + SocketErrorText(SocketLastError());
            continue;
        }
        if (!compat::SetNonBlocking(fd)) {
            last_error = "SetNonBlocking: " + SocketErrorText(SocketLastError());
            CloseSocketFd(fd);
            continue;
        }
#else
        const SocketHandle fd =
            ::socket(entry->ai_family, entry->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                     entry->ai_protocol);
        if (!IsValidSocket(fd)) {
            last_error = std::string("socket: ") + std::strerror(errno);
            continue;
        }
#endif
        if (entry->ai_family == AF_INET6) {
            // 双栈：绑定 "::" 时同时接受 IPv4-mapped 客户端。
            int v6_only = 0;
            (void)compat::SetSockOpt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6_only, sizeof(v6_only));
        }
        // 跨平台「重启不失败」语义：Linux 用 SO_REUSEADDR（只复用 TIME_WAIT）；
        // Windows 用 SO_EXCLUSIVEADDRUSE + SO_LINGER{1,0}——Windows 的
        // SO_REUSEADDR 允许其他进程抢绑同一端口（端口劫持），绝不能直接用。
        // 设置失败就换下一个地址：在 Windows 上忽略失败等于放弃独占，不能
        // 静默继续监听。
        int reuse_error = 0;
        if (!go2cpp::platform::SetReuseAddr(fd, &reuse_error)) {
            last_error = std::string("SetReuseAddr: ") + SocketErrorText(reuse_error);
            CloseSocketFd(fd);
            continue;
        }
        if (reuse_port) {
#if !defined(_WIN32)
            // 多队列必须所有 socket 都设 REUSEPORT，否则第二个 bind 直接
            // EADDRINUSE。失败时明确报错，由 Link 回退单队列而不是静默半开。
            const int reuse = 1;
            if (compat::SetSockOpt(fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse)) != 0) {
                last_error = "SO_REUSEPORT: " + SocketErrorText(SocketLastError());
                CloseSocketFd(fd);
                continue;
            }
#else
            // Windows（Winsock）没有 SO_REUSEPORT，也不能拿 SO_REUSEADDR 顶替：
            // 后者在 Windows 上允许别人抢绑同一端口。这里显式告警一次，再按
            // 单进程监听继续——其余队列会在 bind 时失败，由 Link 退化为单队列，
            // 调用方从这条 warning 能知道多进程/多队列语义已经丢失。
            static std::once_flag reuse_port_warned;
            std::call_once(reuse_port_warned, [] {
                std::fprintf(stderr,
                             "[bento][warn] SO_REUSEPORT is unavailable on Windows; "
                             "UdpSocket degrades to single-process listen\n");
            });
#endif
        }
        // 突发流量下内核接收队列是 UDP 的第一道丢包点：默认 rmem ~212KB，
        // 多 peer 场景下 150 个 80B 小包叠加 skb 开销就可能溢出。统一抬到
        // 1MB（内核按 rmem_max 截断），显著降低回环与弱网突发丢包。
        const int socket_buffer_bytes = 1 << 20;
        (void)compat::SetSockOpt(fd, SOL_SOCKET, SO_RCVBUF, &socket_buffer_bytes,
                                 sizeof(socket_buffer_bytes));
        (void)compat::SetSockOpt(fd, SOL_SOCKET, SO_SNDBUF, &socket_buffer_bytes,
                                 sizeof(socket_buffer_bytes));
#if defined(_WIN32)
        const int bind_result =
            ::bind(ToNative(fd), entry->ai_addr, static_cast<int>(entry->ai_addrlen));
#else
        const int bind_result = ::bind(fd, entry->ai_addr, entry->ai_addrlen);
#endif
        if (bind_result < 0) {
            last_error = "bind: " + SocketErrorText(SocketLastError());
            CloseSocketFd(fd);
            continue;
        }
        sockaddr_storage local{};
#if defined(_WIN32)
        int local_length = static_cast<int>(sizeof(local));
        const int name_result = ::getsockname(
            ToNative(fd), reinterpret_cast<sockaddr*>(&local), &local_length);
#else
        socklen_t local_length = sizeof(local);
        const int name_result =
            ::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &local_length);
#endif
        if (name_result < 0) {
            last_error = "getsockname: " + SocketErrorText(SocketLastError());
            CloseSocketFd(fd);
            continue;
        }
        m_fd = fd;
        // 先发布无锁快照，再把对象交给调用方；接收/发送线程读它决定 fd。
        m_fd_cache.store(fd, std::memory_order_release);
        m_family = entry->ai_family;
        if (local.ss_family == AF_INET) {
            sockaddr_in local_v4{};
            std::memcpy(&local_v4, &local, sizeof(local_v4));
            m_local_port = ntohs(local_v4.sin_port);
        } else if (local.ss_family == AF_INET6) {
            sockaddr_in6 local_v6{};
            std::memcpy(&local_v6, &local, sizeof(local_v6));
            m_local_port = ntohs(local_v6.sin6_port);
        }
        ::freeaddrinfo(result);
        return true;
    }
    if (error != nullptr) {
        *error = last_error.empty() ? "bind: no usable address" : last_error;
    }
    ::freeaddrinfo(result);
    return false;
}

void UdpSocket::Close() noexcept {
    // 独占锁：等在途的 poll/recv/sendto 退出后再关 fd，避免 fd 被复用。
    std::unique_lock<std::shared_mutex> lifecycle(m_lifecycle);
    if (IsValidSocket(m_fd)) {
        CloseSocketFd(m_fd);
        m_fd = kInvalidSocket;
    }
    m_fd_cache.store(kInvalidSocket, std::memory_order_release);
    m_local_port = 0;
}

bool UdpSocket::ConfigurePathMtu(bool enable, std::string* error) {
#if defined(_WIN32)
    // **Windows 没有路径 MTU 发现**。PMTUD 依赖两个 Linux 专有原语：
    //  1. `IP_MTU_DISCOVER`/`IPV6_MTU_DISCOVER`——给数据报打 DF 位、禁止本机
    //     分片，超 MTU 时让内核立即失败而不是静默分片；
    //  2. `MSG_ERRQUEUE` + `IP_RECVERR`/`IPV6_RECVERR`——把 ICMP
    //     “fragmentation needed”里的下一跳 MTU 交回用户态。
    // Winsock 两者都没有：唯一的 MTU 反馈 `WSAIoctl(SIO_TCP_INFO)` 只覆盖
    // TCP（且是当前连接的近似值，不是路径探测），UDP 上只剩「应用层固定
    // 保守 MTU（1200B）」这一条路。那不是 PMTUD，因此这里返回
    // `kPlatformUnsupported` 而不是静默假装配置成功。
    if (!enable) {
        return true;  // 未请求 PMTUD：不需要平台能力。
    }
    (void)m_fd;
    SetPlatformUnsupported(
        error, "path_mtu_discovery",
        "Windows has no IP_MTU_DISCOVER/IP_RECVERR/MSG_ERRQUEUE; "
        "only WSAIoctl(SIO_TCP_INFO) for TCP or a fixed 1200B UDP MTU");
    return false;
#else
    (void)error;  // POSIX 分支没有失败路径：setsockopt 失败保持原有静默语义。
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    if (!IsValidSocket(m_fd)) {
        return true;  // 未打开：没有可配置的 socket，不属于平台能力缺失。
    }
    // DF：PMTUD 开启时禁止内核分片，让超 MTU 的包立即失败并产生 ICMP。
    const int discover = enable ? IP_PMTUDISC_DO : IP_PMTUDISC_DONT;
    if (m_family == AF_INET6) {
        (void)::setsockopt(ToNative(m_fd), IPPROTO_IPV6, IPV6_MTU_DISCOVER, &discover, sizeof(discover));
    } else {
        (void)::setsockopt(ToNative(m_fd), IPPROTO_IP, IP_MTU_DISCOVER, &discover, sizeof(discover));
    }
    // 错误队列：接收 ICMP“fragmentation needed / unreachable”的 MTU 通知。
    const int on = 1;
    (void)::setsockopt(ToNative(m_fd), IPPROTO_IP, IP_RECVERR, &on, sizeof(on));
    (void)::setsockopt(ToNative(m_fd), IPPROTO_IPV6, IPV6_RECVERR, &on, sizeof(on));
    return true;
#endif
}

int UdpSocket::ReceiveMtuError(std::uint32_t* reported_mtu) noexcept {
#if defined(_WIN32)
    // 见 ConfigurePathMtu：Windows 没有 ICMP 错误队列，永远读不到 MTU 事件。
    // 返回专门的状态码（-2），调用方据此停止轮询并记录一次「平台不支持」，
    // 而不是把它混进「本轮无事件（0）」里无限空转。
    (void)reported_mtu;
    return -2;
#else
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    if (!IsValidSocket(m_fd) || reported_mtu == nullptr) {
        return -1;
    }
    alignas(cmsghdr) std::uint8_t control[512];
    std::uint8_t payload_byte = 0;
    iovec iov{};
    iov.iov_base = &payload_byte;
    iov.iov_len = sizeof(payload_byte);
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    const ssize_t received = ::recvmsg(ToNative(m_fd), &msg, MSG_ERRQUEUE | MSG_DONTWAIT);
    if (received < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return 0;
        }
        return -1;
    }
    for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        const bool ipv4_error =
            cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_RECVERR;
        const bool ipv6_error =
            cmsg->cmsg_level == IPPROTO_IPV6 && cmsg->cmsg_type == IPV6_RECVERR;
        if (!ipv4_error && !ipv6_error) {
            continue;
        }
        if (cmsg->cmsg_len < CMSG_LEN(sizeof(sock_extended_err))) {
            continue;
        }
        const auto* error =
            reinterpret_cast<const sock_extended_err*>(CMSG_DATA(cmsg));
        if (error->ee_origin != SO_EE_ORIGIN_ICMP &&
            error->ee_origin != SO_EE_ORIGIN_ICMP6) {
            continue;
        }
        if (error->ee_errno == EMSGSIZE) {
            const std::uint32_t overhead = m_family == AF_INET6 ? 48U : 28U;
            const std::uint32_t ip_mtu = error->ee_info;
            *reported_mtu = ip_mtu > overhead ? ip_mtu - overhead : kMinPathMtu;
            return 1;
        }
        if (error->ee_errno == ENETUNREACH || error->ee_errno == EHOSTUNREACH ||
            error->ee_errno == ENOBUFS) {
            // 没有具体 MTU 的不可达：退回保守值。
            *reported_mtu = 1200;
            return 1;
        }
    }
    return 0;
#endif  // _WIN32
}

bool UdpSocket::SendTo(const sockaddr_storage& peer, socklen_t peer_len,
                       const std::uint8_t* data, std::size_t bytes) noexcept {
    // 共享锁：与接收线程的 poll/recv 并发（不互斥），只与 Close/Open 互斥。
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    const SocketHandle fd = m_fd;
    if (!IsValidSocket(fd) || data == nullptr || peer_len == 0 ||
        (peer.ss_family != AF_INET && peer.ss_family != AF_INET6)) {
        return false;
    }
    for (;;) {
        // compat::SendTo 只处理「Windows 缓冲区是 const char*、长度是 int」，
        // 参数顺序/返回值/非阻塞语义与 POSIX sendto 完全一致。
        const ssize_t sent = compat::SendTo(fd, data, bytes, 0,
                                            reinterpret_cast<const sockaddr*>(&peer), peer_len);
        if (sent == static_cast<ssize_t>(bytes)) {
            return true;
        }
        if (sent < 0 && IsInterrupted(SocketLastError())) {
            continue;
        }
        return false;
    }
}

bool UdpSocket::SendTo(const sockaddr_in& peer, const std::uint8_t* data,
                       std::size_t bytes) noexcept {
    sockaddr_storage storage{};
    std::memcpy(&storage, &peer, sizeof(peer));
    return SendTo(storage, sizeof(peer), data, bytes);
}

int UdpSocket::WaitReadable(int timeout_ms) noexcept {
    // 共享锁覆盖整个 poll：发送同样持共享锁，因此「接收线程阻塞在 poll」
    // 不再阻塞任何 sendto（这正是基线里发送被接收循环卡住的根因之一）。
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    const SocketHandle fd = m_fd;
    if (!IsValidSocket(fd)) {
        return -1;
    }
    pollfd descriptor{};
    descriptor.fd = ToNative(fd);
    descriptor.events = POLLIN;
    for (;;) {
        const int result = ::poll(&descriptor, 1, timeout_ms);
        if (result < 0 && IsInterrupted(SocketLastError())) {
            continue;
        }
        if (result <= 0) {
            return result;
        }
        if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) {
            return -1;
        }
        return (descriptor.revents & POLLIN) != 0 ? 1 : 0;
    }
}

int UdpSocket::RecvFrom(std::uint8_t* buffer, std::size_t capacity, sockaddr_storage* from,
                        socklen_t* from_len) noexcept {
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    const SocketHandle fd = m_fd;
    if (!IsValidSocket(fd) || buffer == nullptr) {
        return -1;
    }
    for (;;) {
        sockaddr_storage peer{};
        socklen_t peer_length = sizeof(peer);
        const ssize_t received =
            compat::RecvFrom(fd, buffer, capacity, 0,
                             reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (received >= 0) {
            if (from != nullptr) {
                *from = peer;
            }
            if (from_len != nullptr) {
                *from_len = peer_length;
            }
            return static_cast<int>(received);
        }
        const int receive_error = SocketLastError();
        if (IsInterrupted(receive_error)) {
            continue;
        }
        if (IsWouldBlock(receive_error)) {
            return 0;
        }
        return -1;
    }
}

int UdpSocket::RecvFrom(std::uint8_t* buffer, std::size_t capacity, sockaddr_in* from) noexcept {
    sockaddr_storage peer{};
    socklen_t peer_length = sizeof(peer);
    const int received = RecvFrom(buffer, capacity, &peer, &peer_length);
    if (received <= 0) {
        return received;
    }
    if (peer.ss_family != AF_INET) {
        return -1;
    }
    if (from != nullptr) {
        sockaddr_in v4{};
        std::memcpy(&v4, &peer, sizeof(v4));
        *from = v4;
    }
    return received;
}

int UdpSocket::RecvBatch(std::uint8_t* storage, std::size_t slot_bytes, Datagram* out,
                         int max) noexcept {
    std::shared_lock<std::shared_mutex> lifecycle(m_lifecycle);
    const SocketHandle fd = m_fd;
    if (!IsValidSocket(fd) || storage == nullptr || out == nullptr || slot_bytes == 0 || max <= 0) {
        return -1;
    }
    const int n = max < kMaxRecvBatch ? max : kMaxRecvBatch;
#if defined(_WIN32)
    // **Windows 没有 recvmmsg**（Winsock 一次 WSARecvFrom 只收一个数据报）。
    // 逐包 recvfrom 的语义与 recvmmsg 一致：返回实际读到的包数、0 表示当前
    // 无数据、-1 表示错误，每个数据报仍各占一个槽位。差别只在系统调用次数
    // （N 次 vs 1 次），不改变调用方的正确性假设；单包失败时已读到的包照常
    // 返回（部分成功），与 Linux 的 recvmmsg 一致。
    int count = 0;
    for (int i = 0; i < n; ++i) {
        sockaddr_storage peer{};
        socklen_t peer_length = sizeof(peer);
        const ssize_t received =
            compat::RecvFrom(fd, storage + static_cast<std::size_t>(i) * slot_bytes, slot_bytes,
                             0, reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (received < 0) {
            const int error = SocketLastError();
            if (IsInterrupted(error)) {
                --i;  // 重试同一个槽位：中断不算一个空包。
                continue;
            }
            if (IsWouldBlock(error)) {
                break;  // 已抽干。
            }
            return count > 0 ? count : -1;
        }
        out[i].bytes = static_cast<std::size_t>(received);
        out[i].from = peer;
        out[i].from_len = peer_length;
        ++count;
    }
    return count;
#else
    mmsghdr messages[kMaxRecvBatch] = {};
    iovec iovs[kMaxRecvBatch] = {};
    sockaddr_storage peers[kMaxRecvBatch] = {};
    for (int i = 0; i < n; ++i) {
        iovs[i].iov_base = storage + static_cast<std::size_t>(i) * slot_bytes;
        iovs[i].iov_len = slot_bytes;
        messages[i].msg_hdr.msg_iov = &iovs[i];
        messages[i].msg_hdr.msg_iovlen = 1;
        messages[i].msg_hdr.msg_name = &peers[i];
        messages[i].msg_hdr.msg_namelen = sizeof(sockaddr_storage);
    }
    int received = 0;
    for (;;) {
        received = ::recvmmsg(ToNative(fd), messages, static_cast<unsigned int>(n), MSG_DONTWAIT, nullptr);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    if (received <= 0) {
        if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        }
        return received < 0 ? -1 : 0;
    }
    for (int i = 0; i < received; ++i) {
        out[i].bytes = messages[i].msg_len;
        out[i].from = peers[i];
        out[i].from_len = messages[i].msg_hdr.msg_namelen;
    }
    return received;
#endif  // _WIN32
}

bool UdpSocket::SamePeer(const sockaddr_storage& a, const sockaddr_storage& b) noexcept {
    if (a.ss_family != b.ss_family) {
        return false;
    }
    if (a.ss_family == AF_INET) {
        sockaddr_in av{};
        sockaddr_in bv{};
        std::memcpy(&av, &a, sizeof(av));
        std::memcpy(&bv, &b, sizeof(bv));
        return av.sin_port == bv.sin_port && av.sin_addr.s_addr == bv.sin_addr.s_addr;
    }
    if (a.ss_family == AF_INET6) {
        sockaddr_in6 av{};
        sockaddr_in6 bv{};
        std::memcpy(&av, &a, sizeof(av));
        std::memcpy(&bv, &b, sizeof(bv));
        return av.sin6_port == bv.sin6_port && av.sin6_scope_id == bv.sin6_scope_id &&
               std::memcmp(&av.sin6_addr, &bv.sin6_addr, sizeof(av.sin6_addr)) == 0;
    }
    return false;
}

bool UdpSocket::SamePeer(const sockaddr_in& a, const sockaddr_in& b) noexcept {
    return a.sin_family == b.sin_family && a.sin_port == b.sin_port &&
           a.sin_addr.s_addr == b.sin_addr.s_addr;
}

// ---------------------------------------------------------------------------
// Link
// ---------------------------------------------------------------------------

Link::Link(LinkConfig config) : m_config(std::move(config)), m_rx_buffer(65536) {
    m_rx_batch_storage.resize(static_cast<std::size_t>(UdpSocket::kMaxRecvBatch) * kRxSlotBytes);
    m_rx_batch.resize(UdpSocket::kMaxRecvBatch);
    m_video = std::make_unique<VideoChannel>(
        [this](const std::uint8_t* data, std::size_t bytes) { return SendBuiltFrame(data, bytes); },
        [this](std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes) {
            PushVideoEvent(frame_id, key, data, bytes);
        },
        VideoChannel::Config{m_config.video_fec_group_size});
}

Link::~Link() {
    Close();
}

bool Link::Open(std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_security_error = SecurityError::kOk;
    // 默认安全策略在打开 socket 之前校验：fail fast，不留下半初始化的监听端。
    if (m_config.require_encryption && !m_secure_enabled &&
        m_config.pre_shared_key.empty()) {
        // 检查运行时状态而不只看配置字段：SetPreSharedKey() 允许在 Open
        // 之前单独调用（既有 API 契约），这条路径同样满足默认安全策略。
        m_security_error = SecurityError::kEncryptionRequired;
        if (error != nullptr) {
            *error = SecurityErrorMessage(m_security_error);
        }
        return false;
    }
    if (m_config.require_encryption && !m_config.enable_x25519 &&
        !m_config.allow_legacy_peer) {
        // 本端不发公钥却要求对端必须发，是自相矛盾的严格配置：显式降级
        // 必须同时置 allow_legacy_peer=true，避免「以为自己有前向保密」。
        m_security_error = SecurityError::kLegacyPeerRejected;
        if (error != nullptr) {
            *error =
                "kLegacyPeerRejected: enable_x25519=false is an explicit PSK-only "
                "degradation; set allow_legacy_peer=true to acknowledge it";
        }
        return false;
    }
    std::string local_error;
    std::uint32_t wanted_queues = m_config.rx_queues;
    if (wanted_queues < 1) {
        wanted_queues = 1;
    }
    if (wanted_queues > 16) {
        wanted_queues = 16;
    }
    // 多队列时主 socket 也要设 REUSEPORT，否则后续队列 bind 会失败。
    if (!m_socket.Open(m_config.bind_address, m_config.bind_port, &local_error,
                       wanted_queues > 1)) {
        if (error != nullptr) {
            *error = local_error;
        }
        return false;
    }
    if (!OpenRxQueues(&local_error)) {
        m_socket.Close();
        if (error != nullptr) {
            *error = local_error;
        }
        return false;
    }
    StartRxThreads();
    // remote（P1）优先于旧字段 peer_address；两者都支持 IPv4/IPv6/域名。
    const std::string& peer_address =
        m_config.remote.empty() ? m_config.peer_address : m_config.remote;
    m_peer_configured = !peer_address.empty() && m_config.peer_port != 0;
    m_is_listener = !m_peer_configured;
    if (m_peer_configured) {
        if (!UdpSocket::Resolve(peer_address, m_config.peer_port, &m_peer, &m_peer_len,
                                &local_error)) {
            m_socket.Close();
            if (error != nullptr) {
                *error = local_error;
            }
            return false;
        }
        m_have_peer = true;
    } else {
        m_peer = sockaddr_storage{};
        m_peer_len = 0;
    }
    const std::uint64_t now = NowMs();
    m_last_rx_ms = now;
    m_last_tx_ms = now;
    m_next_ack_tick_ms = now + m_config.ack_interval_ms;
    m_next_heartbeat_ms = now + m_config.heartbeat_interval_ms;
    m_conn_id = 0;
    m_resumed = false;
    m_resume_epoch = false;
    m_peer_resume_epoch_seen = false;
    m_send_resume_ack = false;
    m_have_retired_peer = false;
    m_retired_until_ms = 0;
    ResetPmtud(now);
    if (!m_socket.ConfigurePathMtu(m_config.enable_pmtud, &local_error)) {
        // Windows + enable_pmtud：这是平台能力缺失（kPlatformUnsupported），
        // 不是可重试的 IO 错误。按「不许静默降级」的约定让 Open 失败，把原因
        // 交给调用方决定是否关掉 PMTUD 重来（LinkConfig.enable_pmtud=false 时
        // 路径 MTU 固定为 1200B 的保守值，是显式选择而非偷偷降级）。
        m_socket.Close();
        if (error != nullptr) {
            *error = local_error;
        }
        return false;
    }
    if (!m_config.pre_shared_key.empty()) {
        if (!SetPreSharedKeyLocked(m_config.pre_shared_key.data(),
                                    m_config.pre_shared_key.size())) {
            m_socket.Close();
            m_security_error = SecurityError::kInvalidPsk;
            if (error != nullptr) {
                *error = SecurityErrorMessage(m_security_error);
            }
            return false;
        }
    }
    m_state = LinkState::kIdle;
    return true;
}

bool Link::Connect() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_security_error = SecurityError::kOk;
        if (m_config.require_encryption && !m_secure_enabled) {
            // 纵深防御：即使 Open 后被绕过（例如未来放宽 Open 校验），
            // Connect 也不会把明文 HELLO 发到网上。
            m_security_error = SecurityError::kEncryptionRequired;
            return false;
        }
        if (!m_socket.IsOpen() || m_state != LinkState::kIdle || !m_peer_configured) {
            return false;
        }
        const std::uint64_t now = NowMs();
        m_state = LinkState::kConnecting;
        m_handshake_start_ms = now;
        m_next_hello_ms = now;
        m_hello_attempts = 0;
        m_hello_pto_ms = m_config.hello_initial_pto_ms;
        if (m_session_id == 0) {
            m_session_id = m_config.random_seed != 0
                               ? m_config.random_seed
                               : static_cast<std::uint32_t>(
                                     now ^ (ProcessId() << 16));
        }
        // conn_id 由客户端提议、监听方在 HELLO_ACK 中确认；后续所有帧按它路由。
        if (m_conn_id == 0) {
            m_conn_id = RandomNonZeroU32();
        }
        m_resumed = false;
        m_resume_epoch = false;
        m_have_retired_peer = false;
        if (m_secure_enabled) {
            // 每次连接使用新的 client nonce，避免会话密钥复用；旧 nonce 会被
            // 监听方记入重放缓存，重连不会被误判为重放。
            ResetSecureSession();
            SecureRandomBytes(m_client_nonce, kHandshakeNonceBytes);
            m_handshake_tx_seq = RandomNonZeroU32();
            m_tx_direction = SecureDirection::kClientToServer;
            m_rx_direction = SecureDirection::kServerToClient;
            if (m_config.enable_x25519) {
                // HELLO 前生成临时密钥对；私钥保留到 HELLO_ACK 到达后立即清零。
                // 生成失败时公钥保持全零，对端会按纯 PSK 回退（不会静默错误）。
                (void)GenerateX25519KeyPair();
            } else {
                // 显式纯 PSK：不发公钥，HELLO 退回旧长度。
                ClearX25519Ephemeral();
                std::memset(m_x25519_public, 0, sizeof(m_x25519_public));
            }
        }
        SendHello();  // 只入队，出锁后统一发送。
    }
    (void)DrainTx();
    return true;
}

bool Link::insecure_plaintext() const noexcept {
    return !m_config.require_encryption && !m_secure_enabled;
}

void Link::Close() {
    // 先停收包线程：它们还持有各队列 fd，必须在 socket 关闭前退出。
    StopRxThreads();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // 关闭前把服务端会话快照写入缓存，供对端下一次 0-RTT 恢复使用。
        CacheServerSession();
        m_state = LinkState::kClosed;
        m_socket.Close();
        for (auto& queue : m_rx_queues) {
            if (queue) {
                queue->socket.Close();
            }
        }
        if (m_secure_enabled) {
            ResetSecureSession();
        }
    }
    // 丢弃队列里还没发出的帧，并唤醒等待这些帧的发送线程（返回失败）。
    // 锁顺序与 SendBuiltFrame 一致（m_mutex → m_tx_mutex），不会与 drainer 交叉。
    {
        std::lock_guard<std::mutex> tx_lock(m_tx_mutex);
        m_tx_queue.clear();
        m_tx_drained = m_tx_enqueued;
        m_tx_last_ok = false;
        m_tx_pending.store(false, std::memory_order_release);
    }
    m_tx_cv.notify_all();
}

int Link::RunOnce(int timeout_ms) {
    // 阶段 1（锁外）：poll。socket 层用共享锁保护 fd 生命周期，发送路径也
    // 持共享锁，因此「接收线程阻塞在 poll」不再阻塞任何 Send*（基线里发送
    // 线程会被整段 poll 挡住，p99 达到 timeout 的量级）。
    if (!m_socket.IsOpen()) {
        DispatchEvents();
        return 0;
    }
    int wait_ms = timeout_ms;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_socket.IsOpen()) {
            return 0;
        }
        PollPathMtuErrors();
        // 关键：poll 超时钳制到最近定时器。旧实现直接 poll(timeout_ms)，
        // 应用传 RunOnce(50) 时 ACK tick（ack_interval）/PTO/TLP/心跳全被
        // 推迟最多 50ms——单线程事件循环里可靠层的时间精度等于调用方
        // 的 timeout，而不是协议的定时器。定时器已到期时返回 0（先干活）。
        wait_ms = ClampPollTimeout(timeout_ms, NowMs());
    }
    bool rx_drained = false;
    const int processed = ReceiveOnce(wait_ms, &rx_drained);
    if (processed < 0) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_stats.poll_errors;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        PollPathMtuErrors();
        if (processed > 0) {
            // quickack：本批数据已确认收到、接收队列也抽干了，立刻回 ACK。
            // 队列没抽干时按「每 2 帧 / 出现乱序」阈值合并，避免 ACK 风暴。
            FlushImmediateAcks(NowMs(), rx_drained);
        }
        Tick(NowMs());
    }
    if (m_events_pending.load(std::memory_order_acquire)) {
        DispatchEvents();
    }
    if (m_tx_pending.load(std::memory_order_acquire)) {
        DrainTx();
    }
    return processed > 0 ? processed : 0;
}

UdpSocket& Link::RxSocket(std::size_t index) noexcept {
    if (index == 0 || index >= m_rx_queues.size() || m_rx_queues[index] == nullptr) {
        return m_socket;
    }
    return m_rx_queues[index]->socket;
}

bool Link::OpenRxQueues(std::string* error) {
    std::uint32_t wanted = m_config.rx_queues;
    if (wanted < 1) {
        wanted = 1;
    }
    if (wanted > 16) {
        wanted = 16;
    }
    m_rx_queue_count = wanted;
    m_rx_threads = m_config.rx_threads < wanted ? m_config.rx_threads : wanted;
    m_rx_queues.clear();
    m_rx_queues.reserve(wanted);
    for (std::uint32_t i = 0; i < wanted; ++i) {
        auto queue = std::make_unique<RxQueue>();
        queue->ring_capacity = kRxRingSlots;
        queue->ring_slots.resize(static_cast<std::size_t>(kRxRingSlots) * kRxSlotBytes);
        queue->ring_len.resize(kRxRingSlots);
        queue->ring_peer.resize(kRxRingSlots);
        queue->ring_peer_len.resize(kRxRingSlots);
        m_rx_queues.push_back(std::move(queue));
    }
    if (m_rx_queue_count == 1) {
        return true;
    }
    const std::uint16_t port = m_socket.local_port();
    std::size_t opened = 1;
    std::string queue_error;
    for (std::size_t i = 1; i < m_rx_queue_count; ++i) {
        if (!m_rx_queues[i]->socket.Open(m_config.bind_address, port, &queue_error, true)) {
            break;
        }
        ++opened;
    }
    if (opened < m_rx_queue_count) {
        // 内核不支持 SO_REUSEPORT 或端口被占：回退到已打开的数量。
        for (std::size_t i = opened; i < m_rx_queue_count; ++i) {
            m_rx_queues[i]->socket.Close();
        }
        m_rx_queue_count = opened;
        if (m_rx_threads > opened) {
            m_rx_threads = static_cast<std::uint32_t>(opened);
        }
        if (opened == 1) {
            if (error != nullptr) {
                *error = queue_error.empty() ? "SO_REUSEPORT unavailable" : queue_error;
            }
        }
    }
    return true;
}

void Link::StartRxThreads() {
    if (m_rx_threads == 0 || m_rx_queue_count == 0) {
        return;
    }
#if defined(_WIN32)
    // **Windows 没有 eventfd**：收包线程要把「环里已有数据」这个提示交给调用
    // 线程，而 `WSAPoll` 只接受 socket（`CreateEvent` 的 HANDLE 不能参与等待）。
    // 真要做就得自建 socket pair 当 self-pipe（多一对 fd + 生命周期管理）；
    // 本实现不糊这层，直接显式退回无线程轮询（`ReceiveOnce` 的 else 分支），
    // 语义完整、只是少了并发收包。告警一次，避免调用方误以为 `rx_threads`
    // 配置已经生效。
    static std::once_flag rx_threads_warned;
    std::call_once(rx_threads_warned, [] {
        std::fprintf(stderr,
                     "[bento][warn] rx_threads requires Linux eventfd; "
                     "Link falls back to single-thread poll on Windows\n");
    });
    m_rx_threads = 0;
    return;
#else
    m_rx_event_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m_rx_event_fd < 0) {
        // 拿不到 eventfd 就退回「调用线程轮询所有队列」，不影响正确性。
        m_rx_threads = 0;
        return;
    }
    m_rx_stop.store(false, std::memory_order_release);
    for (std::uint32_t t = 0; t < m_rx_threads && t < m_rx_queue_count; ++t) {
        m_rx_queues[t]->thread = std::thread([this, t]() { RxLoop(t); });
        m_rx_queues[t]->thread_started = true;
    }
#endif  // _WIN32
}

void Link::StopRxThreads() noexcept {
    m_rx_stop.store(true, std::memory_order_release);
    for (auto& queue : m_rx_queues) {
        if (queue && queue->thread_started) {
            if (queue->thread.joinable()) {
                queue->thread.join();
            }
            queue->thread_started = false;
        }
    }
#if !defined(_WIN32)
    if (m_rx_event_fd >= 0) {
        ::close(m_rx_event_fd);
        m_rx_event_fd = -1;
    }
#endif
    m_rx_threads = 0;
}

#if !defined(_WIN32)
void Link::RxLoop(std::size_t thread_index) {
    std::vector<pollfd> fds;
    std::vector<std::size_t> queue_of;
    for (std::size_t q = thread_index; q < m_rx_queue_count; q += m_rx_threads) {
        const SocketHandle fd = RxSocket(q).fd();
        if (!IsValidSocket(fd)) {
            continue;
        }
        pollfd descriptor{};
        descriptor.fd = ToNative(fd);
        descriptor.events = POLLIN;
        fds.push_back(descriptor);
        queue_of.push_back(q);
    }
    if (fds.empty()) {
        return;
    }
    std::vector<std::uint8_t> storage(static_cast<std::size_t>(UdpSocket::kMaxRecvBatch) *
                                      kRxSlotBytes);
    std::vector<UdpSocket::Datagram> batch(UdpSocket::kMaxRecvBatch);
    while (!m_rx_stop.load(std::memory_order_acquire)) {
        int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 50);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            continue;
        }
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if ((fds[i].revents & POLLIN) == 0) {
                continue;
            }
            const int n = RxSocket(queue_of[i]).RecvBatch(storage.data(), kRxSlotBytes,
                                                          batch.data(),
                                                          UdpSocket::kMaxRecvBatch);
            if (n <= 0) {
                continue;
            }
            bool pushed = false;
            for (int j = 0; j < n; ++j) {
                pushed |= RxRingPush(
                    *m_rx_queues[queue_of[i]],
                    storage.data() + static_cast<std::size_t>(j) * kRxSlotBytes, batch[j].bytes,
                    batch[j].from, batch[j].from_len);
            }
            if (pushed) {
                const std::uint64_t one = 1;
                const ssize_t written = ::write(m_rx_event_fd, &one, sizeof(one));
                (void)written;
            }
        }
    }
}
#endif  // _WIN32

bool Link::RxRingPush(RxQueue& queue, const std::uint8_t* data, std::size_t bytes,
                      const sockaddr_storage& from, socklen_t from_len) noexcept {
    if (queue.ring_capacity == 0 || bytes > kRxSlotBytes) {
        return false;
    }
    const std::uint32_t head = queue.ring_head.load(std::memory_order_relaxed);
    const std::uint32_t tail = queue.ring_tail.load(std::memory_order_acquire);
    if (head - tail >= queue.ring_capacity) {
        return false;  // 环满：丢包，可靠性由通道重传兜底。
    }
    const std::uint32_t index = head % queue.ring_capacity;
    std::memcpy(queue.ring_slots.data() + static_cast<std::size_t>(index) * kRxSlotBytes, data,
                bytes);
    queue.ring_len[index] = static_cast<std::uint16_t>(bytes);
    queue.ring_peer[index] = from;
    queue.ring_peer_len[index] = from_len;
    queue.ring_head.store(head + 1, std::memory_order_release);
    return true;
}

int Link::DrainRxRings(int budget, bool* drained) {
    int processed = 0;
    if (drained != nullptr) {
        *drained = true;
    }
    for (std::size_t qi = 0; qi < m_rx_queue_count; ++qi) {
        RxQueue& queue = *m_rx_queues[qi];
        for (;;) {
            if (processed >= budget) {
                if (drained != nullptr) {
                    *drained = false;
                }
                return processed;
            }
            const std::uint32_t tail = queue.ring_tail.load(std::memory_order_relaxed);
            const std::uint32_t head = queue.ring_head.load(std::memory_order_acquire);
            if (tail == head) {
                break;
            }
            const std::uint32_t index = tail % queue.ring_capacity;
            const std::uint8_t* data =
                queue.ring_slots.data() + static_cast<std::size_t>(index) * kRxSlotBytes;
            const std::size_t bytes = queue.ring_len[index];
            const sockaddr_storage from = queue.ring_peer[index];
            const socklen_t from_len = queue.ring_peer_len[index];
            queue.ring_tail.store(tail + 1, std::memory_order_release);
            bool stop = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_stats.frames_received;
                m_stats.bytes_received += static_cast<std::uint64_t>(bytes);
                HandleFrame(data, bytes, from, from_len);
                ++processed;
                stop = (m_state == LinkState::kTimedOut || m_state == LinkState::kClosed);
            }
            if (m_events_pending.load(std::memory_order_acquire)) {
                DispatchEvents();
            }
            if (m_tx_pending.load(std::memory_order_acquire)) {
                DrainTx();
            }
            if (stop) {
                if (drained != nullptr) {
                    *drained = false;
                }
                return processed;
            }
        }
    }
    return processed;
}

int Link::PollRxQueues(int timeout_ms) {
    pollfd fds[16] = {};
    std::size_t queue_of[16] = {};
    std::size_t n = 0;
    for (std::size_t q = 0; q < m_rx_queue_count && n < 16; ++q) {
        const SocketHandle fd = RxSocket(q).fd();
        if (!IsValidSocket(fd)) {
            continue;
        }
        fds[n].fd = ToNative(fd);
        fds[n].events = POLLIN;
        queue_of[n] = q;
        ++n;
    }
    if (n == 0) {
        return -1;
    }
    int ready = 0;
    for (;;) {
        ready = ::poll(fds, static_cast<nfds_t>(n), timeout_ms);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    if (ready <= 0) {
        return ready;
    }
    m_rx_ready_count = 0;
    for (std::size_t i = 0; i < n && m_rx_ready_count < 16; ++i) {
        if ((fds[i].revents & (POLLIN | POLLERR)) != 0) {
            m_rx_ready[m_rx_ready_count++] = queue_of[i];
        }
    }
    return ready;
}

/**
 * @brief 从接收队列批量收包并完成链路层协议处理，单次最多处理 kMaxFramesPerRun 帧。
 * @param wait_ms [in] poll 等待上限——毫秒；0 表示不等待直接返回，负数按 poll 语义视为无限等待。
 * @param rx_drained [out] 接收队列是否已抽干——可为 nullptr（调用方不关心）；仅在正常路径写入，poll 失败时不保证。
 * @return
 * - >0：本次处理的帧数——调用方**必须**继续驱动事件循环，不得据此判定连接结束；
 * - 0：本轮无包/未就绪——调用方**不要**忙等，交给 RunFor/Tick 让出 CPU；
 * - -1：poll/recv 系统调用失败（EINTR 已内部重试）——调用方**必须**检查 errno 并按致命错误处理，不要重试同一链路。
 * ## 定位
 * 链路层唯一收包入口（RunOnce/RunFor → ReceiveOnce）。写错会导致丢包、丢唤醒或重复派发：
 * 收包线程模式的 eventfd 唤醒一旦丢失，整条链路会静默挂死且没有任何错误返回。
 * ## 步骤
 * step1. 复位 rx_drained，按 m_rx_threads 选择「收包线程环」或「单线程 poll」路径；
 * step2. 线程模式先 drain 无锁环，再 poll eventfd（先 drain 后 poll 才不会漏唤醒）；
 * step3. eventfd 就绪时读走计数并再次 drain，把新到数据报交给协议层；
 * step4. 无线程模式 poll 就绪队列，逐队列 recvmmsg 批量收包直到抽干或耗尽预算；
 * step5. 每帧持 m_mutex 更新统计并 HandleFrame，随后立即处理待派发事件与待发帧；
 * step6. 状态进入超时/关闭时提前返回，不再处理剩余帧。
 * ## 并发/失败语义
 * - 调用约束：链路所有者线程调用；收包线程模式下收包线程只写无锁环，不碰协议状态。
 * - 原子性：HandleFrame 全程持 m_mutex；事件派发与 DrainTx 在锁外执行，回调用 Send* / Close 不会重入。
 * - 失败语义：不抛异常，错误以 -1 + errno 返回；失败后链路状态与队列不变（统计计数除外）。
 * - 不变量：返回 >0 时每帧都已过 conn_id/重放校验；rx_drained 仅在确认对应队列空后才置 true。
 */
int Link::ReceiveOnce(int wait_ms, bool* rx_drained) {
    // step1: 先复位抽出标志；两条路径都只在确认本轮处理完时才改写它。
    int processed = 0;
    if (rx_drained != nullptr) {
        *rx_drained = false;
    }

#if !defined(_WIN32)
    // step2: 先 drain 再 poll：收包线程 push 之后才写 eventfd，顺序反过来会丢唤醒。
    // ---- 线程模式：收包线程已经把数据报放进无锁环，这里只做协议处理 ----
    if (m_rx_threads > 0 && m_rx_event_fd >= 0) {
        processed += DrainRxRings(kMaxFramesPerRun, rx_drained);
        if (processed == 0) {
            // 先 drain 再 poll：收包线程 push 之后才写 eventfd，因此这里
            // 不会丢失唤醒（drain 之后到达的包一定会让 poll 立刻返回）。
            pollfd descriptor{};
            descriptor.fd = m_rx_event_fd;
            descriptor.events = POLLIN;
            int ready = 0;
            for (;;) {
                ready = ::poll(&descriptor, 1, wait_ms);
                if (ready < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (ready < 0) {
                return -1;
            }
            if (ready > 0) {
                std::uint64_t ticks = 0;
                const ssize_t consumed = ::read(m_rx_event_fd, &ticks, sizeof(ticks));
                (void)consumed;
                processed += DrainRxRings(kMaxFramesPerRun, rx_drained);
            }
        }
        return processed;
    }
#endif  // _WIN32

    // step4: 无线程模式：一次 poll 后把就绪队列抽干，避免每 16 包重新 poll 一次。
    // ---- 无线程：poll 全部队列，就绪队列 recvmmsg 批量收包 ----
    const int ready = PollRxQueues(wait_ms);
    if (ready < 0) {
        return -1;
    }
    if (ready == 0) {
        return 0;
    }
    for (std::size_t i = 0; i < m_rx_ready_count; ++i) {
        const std::size_t q = m_rx_ready[i];
        // 内层循环：一次 poll 之后把该队列抽干（最多 kMaxFramesPerRun）。
        // 原实现只收一批就返回，调用方每次 RunOnce 都要重新 poll —— 每 16
        // 包一次 poll，poll 次数被放大 16 倍，单 peer 吞吐反而腰斩。
        for (;;) {
            int n = 0;
            for (;;) {
                n = RxSocket(q).RecvBatch(m_rx_batch_storage.data(), kRxSlotBytes,
                                          m_rx_batch.data(), UdpSocket::kMaxRecvBatch);
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n < 0) {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_stats.recv_errors;
                break;
            }
            if (n == 0) {
                if (rx_drained != nullptr) {
                    *rx_drained = true;  // 该队列已抽干
                }
                break;
            }
            bool stop = false;
            for (int j = 0; j < n && processed < kMaxFramesPerRun; ++j) {
                const std::uint8_t* data =
                    m_rx_batch_storage.data() + static_cast<std::size_t>(j) * kRxSlotBytes;
                const std::size_t bytes = m_rx_batch[j].bytes;
                const sockaddr_storage from = m_rx_batch[j].from;
                const socklen_t from_len = m_rx_batch[j].from_len;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    ++m_stats.frames_received;
                    m_stats.bytes_received += static_cast<std::uint64_t>(bytes);
                    HandleFrame(data, bytes, from, from_len);
                    ++processed;
                    stop = (m_state == LinkState::kTimedOut || m_state == LinkState::kClosed);
                }
                if (m_events_pending.load(std::memory_order_acquire)) {
                    DispatchEvents();
                }
                if (m_tx_pending.load(std::memory_order_acquire)) {
                    DrainTx();
                }
                // step6: 链路已进入超时/关闭：剩余帧不再处理，立刻把控制权还给调用方。
                if (stop) {
                    return processed;
                }
            }
            if (stop || processed >= kMaxFramesPerRun) {
                return processed;
            }
        }
    }
    return processed;
}

std::uint64_t Link::NextTimerDeadlineMs(std::uint64_t now_ms) const {
    std::uint64_t next = 0;
    auto consider = [&next](std::uint64_t deadline) {
        if (deadline == 0) {
            return;
        }
        if (next == 0 || deadline < next) {
            next = deadline;
        }
    };
    if (m_state == LinkState::kConnecting) {
        consider(m_next_hello_ms);  // 握手重传必须准时。
    }
    if (m_state != LinkState::kConnected) {
        return next;
    }
    bool pending_ack = false;
    for (const auto& entry : m_reliable) {
        if (entry.second->HasPendingAck()) {
            pending_ack = true;
        }
        consider(entry.second->NextTimerDeadlineMs());
    }
    for (const auto& entry : m_unreliable) {
        consider(entry.second->NextTimerDeadlineMs());
    }
    if (m_video != nullptr) {
        consider(m_video->NextTimerDeadlineMs());
    }
    if (pending_ack) {
        consider(m_next_ack_tick_ms);
    }
    consider(m_next_heartbeat_ms);
    (void)now_ms;
    return next;
}

int Link::ClampPollTimeout(int timeout_ms, std::uint64_t now_ms) const {
    if (timeout_ms <= 0) {
        return timeout_ms;  // 0/负数 = 非阻塞或调用方特殊语义，保持原样。
    }
    const std::uint64_t deadline = NextTimerDeadlineMs(now_ms);
    if (deadline == 0) {
        return timeout_ms;
    }
    if (deadline <= now_ms) {
        return 0;  // 定时器已到期：先跑 Tick，别睡。
    }
    const std::uint64_t wait_ms = deadline - now_ms;
    return static_cast<int>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(timeout_ms), wait_ms));
}

void Link::FlushImmediateAcks(std::uint64_t now_ms, bool rx_drained) {
    if (m_state != LinkState::kConnected) {
        return;
    }
    bool sent = false;
    for (auto& entry : m_reliable) {
        ReliableChannel& channel = *entry.second;
        if (!channel.HasUnackedInput()) {
            continue;  // 没有新数据帧：SACK 周期性重报交给 Tick。
        }
        if (!rx_drained && !channel.WantsImmediateAck()) {
            continue;  // 还有积压：按 2 帧/乱序阈值合并，避免 ACK 风暴。
        }
        if (SendAckFrame(entry.first, false)) {
            sent = true;
        }
    }
    if (sent) {
        // 刚确认过：把周期 ACK 往后推一个间隔，避免同一批数据连发两帧 ACK。
        m_next_ack_tick_ms = now_ms + m_config.ack_interval_ms;
    }
}

int Link::RunFor(int duration_ms) {
    const int clamped = std::max(duration_ms, 0);
    const std::uint64_t start = NowMs();
    int total = 0;
    for (;;) {
        const std::uint64_t elapsed = NowMs() - start;
        if (elapsed >= static_cast<std::uint64_t>(clamped)) {
            break;
        }
        const int remaining = clamped - static_cast<int>(elapsed);
        total += RunOnce(std::min(remaining, 5));
    }
    return total;
}

bool Link::PeerMatches(const sockaddr_storage& from) const noexcept {
    return m_have_peer && UdpSocket::SamePeer(from, m_peer);
}

void Link::HandleHello(const FrameView& view, const sockaddr_storage& from,
                       socklen_t from_len) {
    if (m_config.require_encryption) {
        // 纵深防御：严格模式（默认）下监听方绝不接受明文 HELLO，也不回
        // ACK，让发起方按握手超时失败而不是静默降级。正常路径在 Open()
        // 就因缺少 PSK 被拒绝，这里防的是未来放宽 Open 后重新打开的缺口。
        ++m_secure_stats.plaintext_rejected;
        ++m_secure_stats.encryption_required_rejections;
        return;
    }
    if (view.payload_bytes < kHelloBaseBytes || !IsHelloMagic(view.payload)) {
        ++m_stats.invalid_frames;
        return;
    }
    const std::uint32_t session = ReadU32(view.payload + 4);
    const std::uint32_t proposed_conn_id = ReadU32(view.payload + 8);
    if (session == 0) {
        ++m_stats.invalid_frames;
        return;
    }
    if (m_have_peer && !PeerMatches(from)) {
        ++m_stats.unknown_peer_frames;
        return;
    }
    // 能力协商：旧端 HELLO 只有 12B，ReadHelloCaps 返回 0 → 本端降级。
    const std::uint16_t peer_caps = ReadHelloCaps(view.payload, view.payload_bytes);
    const bool peer_sack = (peer_caps & kCapSackExt) != 0;
    m_sack_ext = m_config.enable_sack_ext && peer_sack;
    if (!m_have_peer) {
        m_peer = from;
        m_peer_len = from_len;
        m_have_peer = true;
        m_session_id = session;
        m_conn_id = proposed_conn_id != 0 ? proposed_conn_id : RandomNonZeroU32();
    } else if (session != m_session_id) {
        // 同一地址的新 session：视为对端重启。重置可靠/不可靠/视频通道状态，
        // 否则接收端 expected 会停在新对端永远不会产生的旧 seq 上。
        m_session_id = session;
        m_conn_id = proposed_conn_id != 0 ? proposed_conn_id : RandomNonZeroU32();
        ResetApplicationChannels();
    } else if (m_conn_id == 0) {
        m_conn_id = proposed_conn_id != 0 ? proposed_conn_id : RandomNonZeroU32();
    }

    // 重复 HELLO 也要回 ACK：HELLO_ACK 丢失时客户端会重发 HELLO。
    // 每轮回 handshake_copies 份：高丢包链路下把 ACK 丢失概率从 p 降到 p^2。
    // 双方都支持时才回带 caps 的 14B ACK；对端为旧端时回 12B 旧格式。
    std::uint8_t payload[kHelloCapsBytes];
    const std::uint16_t reply_caps =
        (m_sack_ext && m_config.enable_sack_ext) ? kCapSackExt : 0;
    const std::size_t payload_bytes =
        MakeHelloPayload(session, m_conn_id, reply_caps, payload);
    FrameHeader header;
    header.type = FrameType::kHelloAck;
    header.channel = 0;
    header.conn_id = m_conn_id;
    header.seq = session;
    const std::uint32_t copies = std::max<std::uint32_t>(1U, m_config.handshake_copies);
    for (std::uint32_t copy = 0; copy < copies; ++copy) {
        (void)SendControl(header, nullptr, payload, payload_bytes);
    }
    m_last_rx_ms = NowMs();
    if (m_state != LinkState::kConnected) {
        m_state = LinkState::kConnected;
        ++m_stats.handshakes;
        ResetPmtud(m_last_rx_ms);
        PushConnectedEvent();
    }
}

void Link::HandleHelloAck(const FrameView& view, const sockaddr_storage& from) {
    (void)from;
    if (view.payload_bytes < kHelloBaseBytes || !IsHelloMagic(view.payload)) {
        ++m_stats.invalid_frames;
        return;
    }
    const std::uint32_t session = ReadU32(view.payload + 4);
    const std::uint32_t accepted_conn_id = ReadU32(view.payload + 8);
    if (session != m_session_id || view.header.seq != m_session_id ||
        accepted_conn_id == 0) {
        ++m_stats.invalid_frames;
        return;
    }
    // 对端 HELLO_ACK 带 caps 才启用扩展；旧端回 12B → 降级 32 位位图。
    const std::uint16_t peer_caps = ReadHelloCaps(view.payload, view.payload_bytes);
    m_sack_ext = m_config.enable_sack_ext && (peer_caps & kCapSackExt) != 0;
    m_conn_id = accepted_conn_id;
    m_last_rx_ms = NowMs();
    if (m_state == LinkState::kConnecting) {
        m_state = LinkState::kConnected;
        ++m_stats.handshakes;
        ResetPmtud(m_last_rx_ms);
        PushConnectedEvent();
    }
}

void Link::HandleAckFrame(const FrameView& view) {
    auto it = m_reliable.find(view.header.channel);
    if (it == m_reliable.end()) {
        // 对端 ACK 一个尚未建立的通道：合法但无意义（可能对端先发了数据）。
        return;
    }
    it->second->OnAck(view.ack);
}

void Link::HandleBarrier(const FrameView& view) {
    const std::uint32_t barrier_seq = view.header.seq;
    // 先抬各不可靠通道的 applied_seq，再释放 Relation 的 pending：
    // 这样 barrier 之前的分片/消息按 DropStale 丢弃，barrier 之后的
    // 依赖项可以立即交付。
    for (auto& entry : m_unreliable) {
        entry.second->OnBarrier(barrier_seq);
    }
    m_relation.OnBarrier(barrier_seq);
    ++m_stats.barriers_received;
}

/**
 * @brief 校验并解密一个入站数据报，把合法内层帧交给 DispatchFrame 分派。
 * @param data [in] 原始数据报，含 16B 外层头——借用，仅本函数调用期间有效；不可为 nullptr。
 * @param bytes [in] 数据报长度——字节，必须 >= kFrameHeaderBytes，否则计为 invalid_frames。
 * @param from [in] 数据报源地址——由收包路径填入，未认证前不得用于迁移对端地址。
 * @param from_len [in] from 的实际长度——字节，传给地址比较/更新逻辑。
 * @return 无返回值；所有拒绝路径只累加对应统计计数（invalid/replay/auth/plaintext），不影响链路状态。
 * ## 定位
 * 入站安全边界：所有「这个包是否属于本连接」的判断都收敛在这里。漏一个校验就会让
 * 伪造/重放/迁移前的旧路径包进入可靠通道，造成数据错乱或会话被劫持。
 * ## 步骤
 * step1. 解外层头；解不出直接丢弃（insecure 与 secure 共用此入口）；
 * step2. HELLO/HELLO_ACK 走握手专用路径，避免被当作数据帧处理；
 * step3. 0-RTT：监听方凭 conn_id 尝试从会话缓存接管首包，解不开绝不改状态；
 * step4. 仅已连接状态接受数据帧，并用 conn_id（而非源地址）路由；
 * step5. 迁移静默期内丢弃旧地址来包，防止延迟包把对端地址拉回去；
 * step6. PSK 模式必须 AEAD 认证成功才允许 UpdatePeerAddress，明文档单独计数；
 * step7. 认证/解析成功后刷新 m_last_rx_ms，交给 DispatchFrame。
 * ## 并发/失败语义
 * - 调用约束：仅 Link 所有者线程调用，且调用方已持 m_mutex；本函数不做加锁。
 * - 原子性：单帧要么完整通过全部校验并派发，要么在任一步被丢弃；不存在半更新（地址更新在认证之后）。
 * - 失败语义：不抛异常、不返回错误码，丢弃即返回；失败不改变 m_state 与密钥状态。
 * - 不变量：通过 AEAD 认证的帧才可能改写 m_peer；统计计数单调递增。
 */
void Link::HandleFrame(const std::uint8_t* data, std::size_t bytes,
                        const sockaddr_storage& from, socklen_t from_len) {
    // 加密帧的外层头明文可见（conn_id/wire seq 用于路由与重放窗口），
    // 载荷是内层完整帧的 AEAD 密文；因此先解 16B 头按类型分派。
    FrameHeader outer;
    if (!DecodeHeader(data, bytes, &outer)) {
        ++m_stats.invalid_frames;
        return;
    }
    if (outer.type == FrameType::kHello) {
        HandleHelloPacket(data, bytes, outer, from, from_len);
        return;
    }
    if (outer.type == FrameType::kHelloAck) {
        HandleHelloAckPacket(data, bytes, outer, from);
        return;
    }

    // 0-RTT：监听方对象可能已重建（原 session 不在内存里），凭 conn_id
    // 查进程内会话缓存并试解首包；解不开绝不改变现有状态。
    if (m_secure_enabled && m_is_listener && outer.conn_id != 0 &&
        (m_state != LinkState::kConnected || !m_session_keys_ready ||
         outer.conn_id != m_conn_id)) {
        std::vector<std::uint8_t> adopted_inner;
        if (TryAdoptCachedSession(data, bytes, outer, from, from_len, &adopted_inner)) {
            FrameView view;
            if (!ParseFrame(adopted_inner.data(), adopted_inner.size(), &view)) {
                ++m_secure_stats.malformed_frames;
                return;
            }
            if ((view.header.flags & kFlagResume) != 0) {
                NoteResumeEpoch(view.header.flags);
            }
            m_last_rx_ms = NowMs();
            DispatchFrame(view);
            return;
        }
    }

    if (m_state != LinkState::kConnected) {
        ++m_stats.unknown_peer_frames;
        return;
    }
    if (m_secure_enabled && (outer.flags & kFlagEncrypted) == 0) {
        // PSK 模式下所有数据必须加密；先于 conn_id 检查计数，
        // 让注入的明文帧有独立可观测指标。
        ++m_secure_stats.plaintext_rejected;
        return;
    }
    // P2：按 conn_id 路由，而不是源 IP:port。迁移后的新地址也会通过。
    if (!ConnIdMatches(outer)) {
        ++m_stats.conn_id_mismatch_frames;
        return;
    }
    const std::uint64_t now = NowMs();
    if (m_have_retired_peer && now >= m_retired_until_ms) {
        m_have_retired_peer = false;
    }
    if (IsRetiredPeer(from, now)) {
        // 迁移静默期：旧地址的包（即便 conn_id 正确）直接丢弃，
        // 防止旧路径的延迟包/重放包把对端地址拉回去。
        ++m_stats.stale_peer_frames;
        return;
    }
    if (m_secure_enabled) {
        if (!m_session_keys_ready) {
            ++m_secure_stats.plaintext_rejected;
            return;
        }
        if ((outer.flags & kFlagEncrypted) == 0) {
            ++m_secure_stats.plaintext_rejected;
            return;
        }
        std::vector<std::uint8_t> inner;
        OpenStatus status = OpenStatus::kMalformed;
        if (!OpenFrame(m_rx_key, m_rx_direction, &m_data_rx_window, data, bytes, &inner,
                       &status)) {
            switch (status) {
                case OpenStatus::kReplay:
                    ++m_secure_stats.replay_drops;
                    break;
                case OpenStatus::kAuthFailed:
                    ++m_secure_stats.auth_failures;
                    break;
                default:
                    ++m_secure_stats.malformed_frames;
                    break;
            }
            return;
        }
        ++m_secure_stats.packets_opened;
        m_secure_stats.encrypted_bytes_received += bytes;
        FrameView view;
        if (!ParseFrame(inner.data(), inner.size(), &view)) {
            ++m_secure_stats.malformed_frames;
            return;
        }
        // 只有通过 AEAD 认证的帧才允许改变对端地址。
        UpdatePeerAddress(from, from_len);
        NoteResumeEpoch(view.header.flags);
        if ((view.header.flags & kFlagResumeAck) != 0) {
            m_resume_epoch = false;
        }
        m_last_rx_ms = NowMs();
        DispatchFrame(view);
        return;
    }
    if ((outer.flags & kFlagEncrypted) != 0) {
        // 对端启用加密而本端没有 PSK：无法认证，按非法帧丢弃。
        ++m_stats.invalid_frames;
        return;
    }
    FrameView view;
    if (!ParseFrame(data, bytes, &view)) {
        ++m_stats.invalid_frames;
        return;
    }
    UpdatePeerAddress(from, from_len);
    NoteResumeEpoch(view.header.flags);
    if ((view.header.flags & kFlagResumeAck) != 0) {
        m_resume_epoch = false;
    }
    m_last_rx_ms = NowMs();
    DispatchFrame(view);
}

void Link::DispatchFrame(const FrameView& view) {
    switch (view.header.type) {
        case FrameType::kStream: {
            ReliableChannel* channel = GetOrCreateReliable(view.header.channel);
            if (channel == nullptr) {
                ++m_stats.unknown_peer_frames;
                return;
            }
            channel->OnFrame(view.header, view.payload, view.payload_bytes,
                             view.has_piggyback_ack ? &view.ack : nullptr);
            break;
        }
        case FrameType::kDatagram: {
            UnreliableChannel* channel = GetOrCreateUnreliable(view.header.channel);
            if (channel == nullptr) {
                ++m_stats.unknown_peer_frames;
                return;
            }
            channel->OnFrame(view.header, view.payload, view.payload_bytes);
            break;
        }
        case FrameType::kVideo:
            m_video->OnFrame(view.header, view.payload, view.payload_bytes);
            break;
        case FrameType::kFec: {
            auto it = m_reliable.find(view.header.channel);
            if (it == m_reliable.end()) {
                // 校验帧先于数据帧到达或通道已关闭：合法但无意义。
                ++m_stats.unknown_peer_frames;
                break;
            }
            it->second->OnFecFrame(view.header, view.payload, view.payload_bytes);
            break;
        }
        case FrameType::kAck:
            HandleAckFrame(view);
            break;
        case FrameType::kBarrier:
            HandleBarrier(view);
            break;
        case FrameType::kMaxData: {
            if (view.payload_bytes != kMaxDataPayloadBytes) {
                ++m_stats.invalid_frames;
                break;
            }
            auto it = m_reliable.find(view.header.channel);
            if (it == m_reliable.end()) {
                // 对端为尚未建立的通道通告窗口：合法但无意义。
                ++m_stats.unknown_peer_frames;
                break;
            }
            it->second->OnMaxData(ReadU64(view.payload));
            break;
        }
        case FrameType::kHello:
        case FrameType::kHelloAck:
            break;  // 握手帧在 HandleFrame 中单独处理
        case FrameType::kPmtudProbe:
            HandlePmtudProbe(view);
            break;
        case FrameType::kPmtudAck:
            HandlePmtudAck(view);
            break;
    }
}

void Link::HandleHelloPacket(const std::uint8_t* data, std::size_t bytes,
                             const FrameHeader& outer, const sockaddr_storage& from,
                             socklen_t from_len) {
    if (!m_is_listener && !(m_peer_configured && PeerMatches(from))) {
        ++m_stats.unknown_peer_frames;
        return;
    }
    if (m_secure_enabled) {
        (void)HandleSecureHello(data, bytes, outer, from, from_len);
        return;
    }
    if ((outer.flags & kFlagEncrypted) != 0) {
        ++m_stats.invalid_frames;
        return;
    }
    FrameView view;
    if (!ParseFrame(data, bytes, &view)) {
        ++m_stats.invalid_frames;
        return;
    }
    HandleHello(view, from, from_len);
}

void Link::HandleHelloAckPacket(const std::uint8_t* data, std::size_t bytes,
                                const FrameHeader& outer, const sockaddr_storage& from) {
    if (m_is_listener || !PeerMatches(from)) {
        ++m_stats.unknown_peer_frames;
        return;
    }
    if (m_state == LinkState::kConnected) {
        // 冗余 HELLO_ACK 的第二份：握手已完成，静默忽略（不属于未知来源）。
        return;
    }
    if (m_state != LinkState::kConnecting) {
        ++m_stats.unknown_peer_frames;
        return;
    }
    if (m_secure_enabled) {
        (void)HandleSecureHelloAck(data, bytes, outer, from);
        return;
    }
    if ((outer.flags & kFlagEncrypted) != 0) {
        ++m_stats.invalid_frames;
        return;
    }
    FrameView view;
    if (!ParseFrame(data, bytes, &view)) {
        ++m_stats.invalid_frames;
        return;
    }
    HandleHelloAck(view, from);
}

ReliableChannel* Link::GetOrCreateReliable(std::uint8_t channel) {
    auto it = m_reliable.find(channel);
    if (it != m_reliable.end()) {
        return it->second.get();
    }
    if (m_reliable.size() + m_unreliable.size() >= kMaxChannels) {
        return nullptr;
    }
    auto created = std::make_unique<ReliableChannel>(
        channel, &m_relation,
        [this, channel](std::uint32_t /*seq*/, const std::uint8_t* data, std::size_t bytes) {
            PushStreamEvent(channel, data, bytes);
        },
        m_config.reliable);
    created->SetFrameSink([this](const std::uint8_t* data, std::size_t bytes) {
        return SendBuiltFrame(data, bytes);
    });
    ReliableChannel* raw = created.get();
    m_reliable.emplace(channel, std::move(created));
    return raw;
}

UnreliableChannel* Link::GetOrCreateUnreliable(std::uint8_t channel) {
    auto it = m_unreliable.find(channel);
    if (it != m_unreliable.end()) {
        return it->second.get();
    }
    if (m_reliable.size() + m_unreliable.size() >= kMaxChannels) {
        return nullptr;
    }
    auto created = std::make_unique<UnreliableChannel>(
        channel, &m_relation,
        [this, channel](std::uint32_t /*seq*/, const std::uint8_t* data, std::size_t bytes) {
            PushDatagramEvent(channel, data, bytes);
        });
    created->SetFrameSink([this](const std::uint8_t* data, std::size_t bytes) {
        return SendBuiltFrame(data, bytes);
    });
    UnreliableChannel* raw = created.get();
    m_unreliable.emplace(channel, std::move(created));
    return raw;
}

bool Link::SendBuiltFrame(const std::uint8_t* data, std::size_t bytes) {
    return EnqueueTxFrame(data, bytes);
}

bool Link::EnqueueTxFrame(const std::uint8_t* data, std::size_t bytes) {
    if (!m_socket.IsOpen()) {
        return false;
    }
    if (!m_have_peer) {
        ++m_stats.send_errors;
        return false;
    }
    if (bytes > m_rx_buffer.size()) {
        ++m_stats.send_errors;
        return false;
    }
    // 统一在这里写入 conn_id / kFlagResume：所有通道只负责自己的载荷，
    // 不需要知道链路层连接标识。复用成员 scratch，避免每帧一次堆分配。
    const std::uint8_t* frame = data;
    std::size_t frame_bytes = bytes;
    if ((m_conn_id != 0 || m_resume_epoch || m_send_resume_ack) && bytes >= kFrameHeaderBytes) {
        FrameHeader header;
        if (DecodeHeader(data, bytes, &header)) {
            bool changed = false;
            if (m_conn_id != 0 && header.conn_id != m_conn_id) {
                header.conn_id = m_conn_id;
                changed = true;
            }
            if (m_resume_epoch && (header.flags & kFlagResume) == 0) {
                header.flags = static_cast<std::uint8_t>(header.flags | kFlagResume);
                changed = true;
            }
            if (m_send_resume_ack && (header.flags & kFlagResumeAck) == 0) {
                header.flags = static_cast<std::uint8_t>(header.flags | kFlagResumeAck);
                changed = true;
            }
            if (changed) {
                m_tx_stamp_scratch.assign(data, data + bytes);
                EncodeHeader(header, m_tx_stamp_scratch.data());
                frame = m_tx_stamp_scratch.data();
                frame_bytes = m_tx_stamp_scratch.size();
            }
        }
    }
    // 入队而不是直接发送：真正的 seal/sendto 由 DrainTx() 在锁外完成。
    TxPacket packet;
    packet.frame.assign(frame, frame + frame_bytes);
    {
        std::lock_guard<std::mutex> tx_lock(m_tx_mutex);
        if (m_tx_queue.size() >= kMaxTxQueue) {
            ++m_stats.send_errors;  // 接收线程长期不 drain：按 UDP 语义丢弃。
            return false;
        }
        ++m_tx_enqueued;
        m_tx_queue.push_back(std::move(packet));
    }
    m_tx_pending.store(true, std::memory_order_release);
    return true;
}

bool Link::SendPacketLocked(const std::uint8_t* data, std::size_t bytes) {
    // 调用方必须持有 m_mutex：seal 需要 tx key / wire seq，sendto 需要 peer。
    if (m_secure_enabled) {
        return SealAndSend(data, bytes);
    }
    return SendRawPacket(data, bytes);
}

/**
 * @brief 把发送队列里的帧一次性 seal+sendto 发完，多个生产者只允许一个线程做 drainer。
 * @return
 * - true：队列已清空且本批全部发送成功——调用方**必须**视为「已尽力发出」，但 UDP 不保证送达；
 * - false：队列已清空但有帧发送失败——调用方**必须**累加/上报发送错误，不要重试同一帧；
 * - 本函数不会因队列为空而阻塞返回（只在另一 drainer 在跑时短暂等待）。
 * ## 定位
 * 发送侧唯一出口：所有通道的 Send* 都只入队，真正的 seal/sendto 在这里串行化。
 * 若允许多个 drainer 并发取批，seal 的 wire seq 会乱序、重传窗口错乱，接收端会大面积判丢包。
 * ## 步骤
 * step1. 抢 drainer 资格：队列空且无 drainer 时清 pending 后返回；已有 drainer 则等它收尾再重查；
 * step2. 取走整批帧并记录水位 upto，锁外释放 tx 锁；
 * step3. 持 m_mutex 逐帧 SendPacketLocked（seal 需要 tx key/wire seq，sendto 需要 peer）；
 * step4. 收尾：清 draining、推进 m_tx_drained、记录本批成败；队列仍有新帧则重新置 pending 继续循环。
 * ## 并发/失败语义
 * - 调用约束：任意线程可调用；内部用 m_tx_mutex 保证单 drainer，用 m_mutex 保护发送状态。
 * - 原子性：一批帧的 seal+send 在 m_mutex 下串行执行；m_tx_drained 只在整批结束后更新。
 * - 失败语义：单帧 sendto 失败不中断本批（继续发后续帧），最终以 ok 汇总返回；失败帧不重排。
 * - 不变量：同一时刻至多一个 drainer；upto 之前的帧在本函数返回前都已尝试发送。
 */
bool Link::DrainTx() {
    // 循环直到队列为空：等待者醒来后重新检查，而不是「等自己的序号被处理」。
    // 这样即使自己的帧是在 drainer 取批之后才入队的，也会由自己接手发出，
    // 不会出现「等一个永远不会发生的 drained 序号」。
    for (;;) {
        std::vector<TxPacket> batch;
        std::uint64_t upto = 0;
        {
            std::unique_lock<std::mutex> tx_lock(m_tx_mutex);
            if (m_tx_queue.empty()) {
                if (m_tx_draining) {
                    // 已有线程在发：等它收尾后重查（它可能刚取走了我们的帧）。
                    m_tx_cv.wait(tx_lock, [this] { return !m_tx_draining; });
                    continue;
                }
                m_tx_pending.store(false, std::memory_order_release);
                return true;
            }
            if (m_tx_draining) {
                // N 个发送线程不会各自抢锁做 seal+sendto（那会退化成串行）；
                // 只保留一个 drainer，其他人等这一批结束再看队列。
                m_tx_cv.wait(tx_lock, [this] { return !m_tx_draining; });
                continue;
            }
            m_tx_draining = true;
            upto = m_tx_enqueued;
            batch.reserve(m_tx_queue.size());
            while (!m_tx_queue.empty()) {
                batch.push_back(std::move(m_tx_queue.front()));
                m_tx_queue.pop_front();
            }
            m_tx_pending.store(false, std::memory_order_release);
        }
        bool ok = true;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const TxPacket& packet : batch) {
                if (!SendPacketLocked(packet.frame.data(), packet.frame.size())) {
                    ok = false;
                }
            }
        }
        bool more = false;
        {
            std::lock_guard<std::mutex> tx_lock(m_tx_mutex);
            m_tx_draining = false;
            if (upto > m_tx_drained) {
                m_tx_drained = upto;
            }
            m_tx_last_ok = ok;
            more = !m_tx_queue.empty();
            if (more) {
                m_tx_pending.store(true, std::memory_order_release);
            }
        }
        m_tx_cv.notify_all();
        if (!more) {
            return ok;
        }
    }
}

// ---------------------------------------------------------------------------
// 回调事件：锁内入队、锁外派发
// ---------------------------------------------------------------------------
//
// 基线的 recursive_mutex 之所以存在，是因为回调在持锁期间同步触发、而回调
// 里允许再次 Send*。改成事件后：
//   * 锁内只做一次「拷贝载荷 + push_back」，回调耗时不进入临界区；
//   * 派发时不再持有任何链路锁，回调里 Send*/Close 都不会重入；
//   * 无回调（例如压测只计数）时零开销：连事件都不入队。

void Link::PushConnectedEvent() {
    if (!on_connected) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kConnected;
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::PushDisconnectedEvent(const char* reason) {
    if (!on_disconnected) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kDisconnected;
    event.reason = reason;  // Fail() 的 reason 都是字符串字面量，生命周期静态。
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::PushStreamEvent(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes) {
    if (!on_stream) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kStream;
    event.channel = channel;
    if (data != nullptr && bytes > 0) {
        event.data.assign(data, data + bytes);
    }
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::PushDatagramEvent(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes) {
    if (!on_datagram) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kDatagram;
    event.channel = channel;
    if (data != nullptr && bytes > 0) {
        event.data.assign(data, data + bytes);
    }
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::PushVideoEvent(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                          std::size_t bytes) {
    if (!on_video) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kVideo;
    event.channel = kChannelVideo;
    event.frame_id = frame_id;
    event.key = key;
    if (data != nullptr && bytes > 0) {
        event.data.assign(data, data + bytes);
    }
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::PushBandwidthEvent(std::uint64_t bitrate_bps) {
    if (!on_bandwidth) {
        return;
    }
    LinkEvent event;
    event.kind = LinkEvent::Kind::kBandwidth;
    event.bandwidth = bitrate_bps;
    m_events.push_back(std::move(event));
    m_events_pending.store(true, std::memory_order_release);
}

void Link::DispatchEvents() {
    std::vector<LinkEvent> events;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_events.empty()) {
            m_events_pending.store(false, std::memory_order_release);
            return;
        }
        events.swap(m_events);
        m_events_pending.store(false, std::memory_order_release);
    }
    for (const LinkEvent& event : events) {
        switch (event.kind) {
            case LinkEvent::Kind::kConnected:
                if (on_connected) {
                    on_connected();
                }
                break;
            case LinkEvent::Kind::kDisconnected:
                if (on_disconnected) {
                    on_disconnected(event.reason);
                }
                break;
            case LinkEvent::Kind::kStream:
                if (on_stream) {
                    on_stream(event.channel, event.data.data(), event.data.size());
                }
                break;
            case LinkEvent::Kind::kDatagram:
                if (on_datagram) {
                    on_datagram(event.channel, event.data.data(), event.data.size());
                }
                break;
            case LinkEvent::Kind::kVideo:
                if (on_video) {
                    on_video(kChannelVideo, event.frame_id, event.key, event.data.data(),
                             event.data.size());
                }
                break;
            case LinkEvent::Kind::kBandwidth:
                if (on_bandwidth) {
                    on_bandwidth(event.bandwidth);
                }
                break;
        }
    }
}

bool Link::SendRawPacket(const std::uint8_t* data, std::size_t bytes) {
    if (!m_socket.IsOpen() || !m_have_peer) {
        ++m_stats.send_errors;
        return false;
    }
    if (!m_socket.SendTo(m_peer, m_peer_len, data, bytes)) {
        ++m_stats.send_errors;
        if (m_config.enable_pmtud && IsMessageTooLong(SocketLastError())) {
            // DF 生效时内核会直接拒绝超路径 MTU 的包；按 UDP 载荷回退一档。
            const std::uint32_t overhead = m_peer.ss_family == AF_INET6 ? 48U : 28U;
            NotifyPathMtuErrorLocked(bytes > overhead
                                         ? static_cast<std::uint32_t>(bytes) - overhead
                                         : kMinPathMtu);
        }
        return false;
    }
    ++m_stats.frames_sent;
    m_stats.bytes_sent += bytes;
    m_last_tx_ms = NowMs();
    return true;
}

bool Link::SendMaxDataFrame(std::uint8_t channel, std::uint64_t limit) {
    std::uint8_t payload[kMaxDataPayloadBytes];
    WriteU64(payload, limit);
    FrameHeader header;
    header.type = FrameType::kMaxData;
    header.channel = channel;
    header.seq = 0;
    return SendControl(header, nullptr, payload, sizeof(payload));
}

bool Link::SealAndSend(const std::uint8_t* frame, std::size_t bytes) {
    if (!m_session_keys_ready) {
        ++m_stats.send_errors;
        return false;
    }
    std::uint32_t seq = m_tx_wire_seq + 1;
    if (seq == 0) {
        seq = 1;  // wire seq 0 保留；2^32 回绕在实际连接中不会发生。
    }
    std::vector<std::uint8_t> sealed;
    if (!SealFrame(m_tx_key, m_tx_direction, seq, frame, bytes, &sealed)) {
        ++m_stats.send_errors;
        return false;
    }
    // 先推进 seq 再发送：即使 UDP 发送失败，也绝不能复用同一 (key, nonce)
    // 加密另一份明文（ChaCha20 的 nonce 重用会破坏机密性）。
    m_tx_wire_seq = seq;
    if (!SendRawPacket(sealed.data(), sealed.size())) {
        return false;
    }
    ++m_secure_stats.packets_sealed;
    m_secure_stats.encrypted_bytes_sent += sealed.size();
    return true;
}

bool Link::SendControl(const FrameHeader& header, const AckState* ack, const std::uint8_t* payload,
                       std::size_t bytes) {
    const std::vector<std::uint8_t> frame = BuildFrame(header, ack, payload, bytes);
    if (frame.empty()) {
        ++m_stats.send_errors;
        return false;
    }
    return SendBuiltFrame(frame.data(), frame.size());
}

void Link::SendHello() {
    if (!m_peer_configured || !m_have_peer) {
        return;
    }
    if (m_hello_attempts > 0) {
        ++m_stats.hello_retransmits;
    }
    ++m_hello_attempts;
    const std::uint64_t now = NowMs();
    if (m_secure_enabled) {
        // 重传复用同一份缓存密文（同一 wire seq）：监听方按「当前 nonce
        // 的重复 HELLO」幂等重发 HELLO_ACK，不会把重传误判为重放攻击。
        (void)SendSecureHello();
    } else {
        std::uint8_t payload[kHelloCapsBytes];
        // 每次重新握手都从「未协商」开始：只有对端 HELLO_ACK 带 caps 才启用，
        // 避免重连到旧端时沿用上一会话的协商结果。
        m_sack_ext = false;
        const std::uint16_t caps = m_config.enable_sack_ext ? kCapSackExt : 0;
        const std::size_t payload_bytes =
            MakeHelloPayload(m_session_id, m_conn_id, caps, payload);
        FrameHeader header;
        header.type = FrameType::kHello;
        header.channel = 0;
        header.conn_id = m_conn_id;
        header.seq = m_session_id;
        // 冗余份数：40% 丢包下 2 份把单轮到达率从 60% 提到 84%。
        const std::uint32_t copies = std::max<std::uint32_t>(1U, m_config.handshake_copies);
        for (std::uint32_t copy = 0; copy < copies; ++copy) {
            (void)SendControl(header, nullptr, payload, payload_bytes);
        }
    }
    m_next_hello_ms = now + m_hello_pto_ms;
    m_hello_pto_ms = std::min(m_hello_pto_ms * 2, m_config.hello_max_pto_ms);
}

bool Link::SendAckFrame(std::uint8_t channel, bool heartbeat) {
    AckState ack;
    ReliableChannel* reliable = nullptr;
    auto it = m_reliable.find(channel);
    if (it != m_reliable.end()) {
        reliable = it->second.get();
        reliable->FillAck(&ack);
    } else {
        ack.ack_seq = 0;
        ack.ack_bits = 0;
        ack.sack_block_count = 0;
    }
    // 只有协商成功才发扩展尾部；否则 block_count 清零，编码器只写 8B，
    // 对旧端保持逐字节兼容的旧格式。
    if (!m_sack_ext) {
        ack.sack_block_count = 0;
    }
    std::uint8_t payload[kAckPayloadMaxBytes];
    const std::size_t payload_bytes = EncodeAckPayload(ack, payload, sizeof(payload));
    if (payload_bytes == 0) {
        ++m_stats.send_errors;
        return false;
    }
    FrameHeader header;
    header.type = FrameType::kAck;
    header.channel = channel;
    header.seq = 0;
    if (!SendControl(header, nullptr, payload, payload_bytes)) {
        return false;
    }
    ++m_stats.acks_sent;
    if (payload_bytes > kAckBytes) {
        ++m_stats.sack_acks_sent;
        m_stats.sack_blocks_sent += ack.sack_block_count;
    }
    if (heartbeat) {
        ++m_stats.heartbeats_sent;
    }
    if (reliable != nullptr) {
        reliable->MarkAckSent();
    }
    return true;
}

/**
 * @brief 推进链路定时器：握手重发/超时、延迟 ACK、心跳、重传、PMTU 与 peer 超时。
 * @param now_ms [in] 当前单调时钟毫秒——由调用方（RunOnce/RunFor）统一采样，保证同一次 tick 内时间一致。
 * @return 无返回值；副作用是发送控制帧、推进通道定时器，或在超时时调用 Fail() 关闭链路。
 * ## 定位
 * 链路层唯一时间驱动点：重传、超时、保活全部依赖它被周期性调用。
 * 若被漏调或调用间隔远大于 ack_interval/heartbeat_interval，会出现 ACK 饥饿、
 * 假掉线（peer timeout）与重传风暴；调用过频则放大 CPU 与无效控制帧。
 * ## 步骤
 * step1. 握手期：按 PTO 宽限判超时并 Fail，否则到点重发 HELLO；
 * step2. 未连接则直接返回，避免对空通道跑定时器；
 * step3. 到 ack_interval 时给所有待确认可靠通道补发延迟 ACK；
 * step4. 到 heartbeat_interval 时发心跳，维持 NAT 映射与对端活跃判定；
 * step5. 驱动可靠通道 OnTimer（重传）并按需通告 MAX_DATA 窗口；
 * step6. 驱动不可靠/视频通道 OnTimer，跳过乱序缺口并回收帧；
 * step7. 上报带宽、探测 PMTU，最后按 peer_timeout 判对端失联。
 * ## 并发/失败语义
 * - 调用约束：Link 所有者线程调用，需持 m_mutex（RunOnce 在锁内调用）。
 * - 原子性：同一 now_ms 下各定时器独立判定；Fail 之后本函数立即返回，不再发任何帧。
 * - 失败语义：不抛异常；发送失败只影响对应控制帧，链路状态由 tick 的超时判定决定。
 * - 不变量：同一 deadline 在一个 tick 内最多触发一次；状态非 kConnected 时不推进数据面定时器。
 */
void Link::Tick(std::uint64_t now_ms) {
    if (m_state == LinkState::kConnecting) {
        // 握手超时按当前退避节奏自适应：固定超时会在「最后一次 HELLO 刚
        // 发出」时判失败，等于白扔那轮重传。宽限 = 当前 PTO（<= hello_max_pto），
        // 短 RTT 链路仍按配置超时快速失败，高 RTT/高丢包链路多等最后一轮。
        const std::uint64_t grace = std::max<std::uint64_t>(
            m_hello_pto_ms, m_config.hello_initial_pto_ms);
        const std::uint64_t timeout =
            static_cast<std::uint64_t>(m_config.handshake_timeout_ms) + grace;
        if (m_hello_attempts >= m_config.hello_max_attempts ||
            (now_ms >= m_handshake_start_ms &&
             now_ms - m_handshake_start_ms >= timeout)) {
            Fail("hello timeout");
            return;
        }
        if (now_ms >= m_next_hello_ms) {
            SendHello();
        }
    }
    if (m_state != LinkState::kConnected) {
        return;
    }

    if (now_ms >= m_next_ack_tick_ms) {
        m_next_ack_tick_ms = now_ms + m_config.ack_interval_ms;
        for (auto& entry : m_reliable) {
            if (entry.second->HasPendingAck()) {
                (void)SendAckFrame(entry.first, false);
            }
        }
    }
    if (now_ms >= m_next_heartbeat_ms) {
        m_next_heartbeat_ms = now_ms + m_config.heartbeat_interval_ms;
        (void)SendAckFrame(kChannelMove, true);
    }
    for (auto& entry : m_reliable) {
        entry.second->OnTimer(now_ms);
        // MAX_DATA：窗口推进后立即通告；丢失时按 refresh 周期幂等重发。
        std::uint64_t limit = 0;
        if (entry.second->PendingMaxData(&limit, now_ms) &&
            SendMaxDataFrame(entry.first, limit)) {
            entry.second->OnMaxDataSent(limit, now_ms);
        }
    }
    // 不可靠流的乱序缓存也按 tick 驱动：缺口等待超时后跳过，避免丢包
    // 把实时通道永久卡在某个缺口上。
    for (auto& entry : m_unreliable) {
        entry.second->OnTimer(now_ms);
    }
    m_video->OnTimer(now_ms);
    MaybeReportBandwidth(now_ms);
    MaybeProbePmtud(now_ms);

    if (now_ms >= m_last_rx_ms && now_ms - m_last_rx_ms > m_config.peer_timeout_ms) {
        Fail("peer timeout");
    }
}

void Link::Fail(const char* reason) {
    if (m_state == LinkState::kTimedOut || m_state == LinkState::kClosed) {
        return;
    }
    // 监听方超时后仍保留会话快照，便于重启/重建后接受 0-RTT。
    CacheServerSession();
    // 握手超时后临时私钥不再有任何用途；不要留在对象内存里。
    ClearX25519Ephemeral();
    m_state = LinkState::kTimedOut;
    ++m_stats.timeouts;
    m_socket.Close();
    PushDisconnectedEvent(reason);
}

// ---------------------------------------------------------------------------
// P2：连接迁移 / 路径 MTU / 0-RTT
// ---------------------------------------------------------------------------

std::uint32_t Link::conn_id() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_conn_id;
}

bool Link::sack_ext_enabled() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_sack_ext;
}

bool Link::ConnIdMatches(const FrameHeader& header) const noexcept {
    return m_conn_id != 0 && header.conn_id == m_conn_id;
}

bool Link::IsRetiredPeer(const sockaddr_storage& from, std::uint64_t now_ms) const noexcept {
    return m_have_retired_peer && now_ms < m_retired_until_ms &&
           UdpSocket::SamePeer(from, m_retired_peer);
}

void Link::UpdatePeerAddress(const sockaddr_storage& from, socklen_t from_len) {
    if (!m_have_peer) {
        m_peer = from;
        m_peer_len = from_len;
        m_have_peer = true;
        return;
    }
    if (UdpSocket::SamePeer(from, m_peer)) {
        return;
    }
    // 对端换了本地地址：记录旧地址并进入静默期，随后按新地址发送。
    m_retired_peer = m_peer;
    m_retired_peer_len = m_peer_len;
    m_have_retired_peer = true;
    m_retired_until_ms = NowMs() + m_config.migration_grace_ms;
    m_peer = from;
    m_peer_len = from_len;
    ++m_stats.peer_migrations;
    // 新地址意味着可能是新一次 0-RTT 恢复：允许再次处理 kFlagResume。
    m_peer_resume_epoch_seen = false;
    m_send_resume_ack = false;
    // 新路径的 MTU 未知，重新从保守值探测。
    ResetPmtud(NowMs());
}

void Link::ResetApplicationChannels() {
    m_reliable.clear();
    m_unreliable.clear();
    m_relation.Reset();
    // 视频重组/FEC 状态绑定旧会话，不能跨恢复复用。
    m_video = std::make_unique<VideoChannel>(
        [this](const std::uint8_t* data, std::size_t bytes) { return SendBuiltFrame(data, bytes); },
        [this](std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes) {
            PushVideoEvent(frame_id, key, data, bytes);
        },
        VideoChannel::Config{m_config.video_fec_group_size});
}

void Link::NoteResumeEpoch(std::uint8_t flags) {
    if ((flags & kFlagResume) == 0) {
        return;
    }
    if (!m_peer_resume_epoch_seen) {
        // 0-RTT 首帧：旧应用的 seq/重组状态全部作废，只保留 wire seq 与密钥。
        m_peer_resume_epoch_seen = true;
        m_send_resume_ack = true;
        ResetApplicationChannels();
        ++m_secure_stats.resumptions;
    }
    ++m_secure_stats.zero_rtt_frames;
}

std::uint32_t Link::PathMtu() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_path_mtu;
}

void Link::NotifyPathMtuError(std::uint32_t reported_mtu) {
    std::lock_guard<std::mutex> lock(m_mutex);
    NotifyPathMtuErrorLocked(reported_mtu);
}

void Link::NotifyPathMtuErrorLocked(std::uint32_t reported_mtu) {
    // 调用方已持有 m_mutex（SendRawPacket / PollPathMtuErrors 都在锁内）。
    if (reported_mtu == 0) {
        return;
    }
    const std::uint32_t bounded =
        std::min(std::max(reported_mtu, kMinPathMtu), m_config.pmtud_max_mtu);
    // ICMP 只会让 MTU 下降；更高的报告不推翻已探测到的值。
    if (bounded >= m_path_mtu) {
        return;
    }
    m_path_mtu = bounded;
    m_pmtud_awaiting_ack = false;
    m_pmtud_attempts = 0;
    m_pmtud_done = true;
    ++m_stats.pmtud_icmp_errors;
}

void Link::PollPathMtuErrors() {
    if (!m_config.enable_pmtud) {
        return;
    }
    for (int i = 0; i < 16; ++i) {
        std::uint32_t reported = 0;
        const int result = m_socket.ReceiveMtuError(&reported);
        if (result <= 0) {
            break;
        }
        NotifyPathMtuErrorLocked(reported);
    }
}

void Link::ResetPmtud(std::uint64_t now_ms) {
    m_path_mtu = 1200;  // 无探测/无 ICMP 时的保守值。
    m_pmtud_done = !m_config.enable_pmtud;
    m_pmtud_awaiting_ack = false;
    m_pmtud_target = 1200;
    m_pmtud_attempts = 0;
    m_pmtud_token = RandomNonZeroU32();
    m_pmtud_next_ms = now_ms + m_config.pmtud_probe_interval_ms;
    m_pmtud_deadline_ms = 0;
}

bool Link::SendPmtudProbe() {
    if (!m_config.enable_pmtud || !m_socket.IsOpen() || !m_have_peer) {
        return false;
    }
    const std::size_t overhead = m_secure_enabled ? kSecureOverheadBytes : 0;
    if (m_pmtud_target <= overhead + kFrameHeaderBytes + kPmtudPayloadBytes) {
        return false;
    }
    const std::size_t frame_bytes = m_pmtud_target - overhead;
    std::vector<std::uint8_t> payload(frame_bytes - kFrameHeaderBytes, 0);
    m_pmtud_token = RandomNonZeroU32();
    WriteU32(payload.data(), m_pmtud_token);
    WriteU32(payload.data() + 4, m_pmtud_target);

    FrameHeader header;
    header.type = FrameType::kPmtudProbe;
    header.channel = 0;
    header.conn_id = m_conn_id;
    header.seq = m_pmtud_token;
    const std::vector<std::uint8_t> frame =
        BuildFrame(header, nullptr, payload.data(), payload.size());
    if (frame.empty()) {
        ++m_stats.send_errors;
        return false;
    }
    if (!SendBuiltFrame(frame.data(), frame.size())) {
        return false;
    }
    ++m_stats.pmtud_probes_sent;
    m_pmtud_awaiting_ack = true;
    m_pmtud_deadline_ms = NowMs() + m_config.pmtud_probe_timeout_ms;
    return true;
}

void Link::MaybeProbePmtud(std::uint64_t now_ms) {
    if (!m_config.enable_pmtud || m_pmtud_done || m_state != LinkState::kConnected) {
        return;
    }
    if (m_pmtud_awaiting_ack) {
        if (now_ms < m_pmtud_deadline_ms) {
            return;
        }
        m_pmtud_awaiting_ack = false;
        if (++m_pmtud_attempts >= m_config.pmtud_probe_attempts) {
            // 无 ICMP 且探针无响应：保持当前（保守）MTU，停止升档。
            ++m_stats.pmtud_blackholes;
            m_pmtud_done = true;
            return;
        }
        m_pmtud_next_ms = now_ms;
    }
    if (now_ms < m_pmtud_next_ms) {
        return;
    }
    if (m_pmtud_target > m_config.pmtud_max_mtu) {
        m_pmtud_done = true;
        return;
    }
    if (!SendPmtudProbe()) {
        m_pmtud_next_ms = now_ms + m_config.pmtud_probe_interval_ms;
    }
}

void Link::HandlePmtudProbe(const FrameView& view) {
    if (view.payload_bytes < kPmtudPayloadBytes) {
        ++m_stats.invalid_frames;
        return;
    }
    std::uint8_t payload[kPmtudPayloadBytes];
    std::memcpy(payload, view.payload, kPmtudPayloadBytes);
    FrameHeader header;
    header.type = FrameType::kPmtudAck;
    header.channel = 0;
    header.conn_id = m_conn_id;
    header.seq = 0;
    if (SendControl(header, nullptr, payload, sizeof(payload))) {
        ++m_stats.pmtud_probes_received;
    }
}

void Link::HandlePmtudAck(const FrameView& view) {
    if (view.payload_bytes < kPmtudPayloadBytes) {
        ++m_stats.invalid_frames;
        return;
    }
    const std::uint32_t token = ReadU32(view.payload);
    const std::uint32_t target = ReadU32(view.payload + 4);
    if (token != m_pmtud_token || target != m_pmtud_target) {
        return;  // 迟到的旧探针 ACK。
    }
    ++m_stats.pmtud_acks_received;
    m_pmtud_awaiting_ack = false;
    m_pmtud_attempts = 0;
    m_path_mtu = std::max(m_path_mtu, std::min(target, m_config.pmtud_max_mtu));
    if (m_pmtud_target >= m_config.pmtud_max_mtu) {
        m_pmtud_done = true;
        return;
    }
    m_pmtud_target =
        std::min(m_config.pmtud_max_mtu, m_pmtud_target + kPmtudStepBytes);
    m_pmtud_next_ms = NowMs() + m_config.pmtud_probe_interval_ms;
}

bool Link::Migrate(const std::string& new_address, std::uint16_t new_port, std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_socket.IsOpen()) {
        if (error != nullptr) {
            *error = "socket not open";
        }
        return false;
    }
    // 迁移只重建主 socket：收包线程必须停，附加队列随旧地址一起关闭，
    // 迁移后退回单队列（新地址上重新开多队列需要重新协商 REUSEPORT 组）。
    StopRxThreads();
    for (auto& queue : m_rx_queues) {
        if (queue) {
            queue->socket.Close();
        }
    }
    m_rx_queue_count = 1;
    UdpSocket replacement;
    if (!replacement.Open(new_address, new_port, error)) {
        return false;
    }
    if (m_have_peer && replacement.family() != m_peer.ss_family) {
        if (error != nullptr) {
            *error = "migrate requires the same address family as peer";
        }
        return false;
    }
    replacement.ConfigurePathMtu(m_config.enable_pmtud);
    // 先成功打开新 socket，再关闭旧 socket：失败时旧链路仍可用。
    m_socket.Close();
    m_socket = std::move(replacement);
    m_last_tx_ms = NowMs();
    ResetPmtud(m_last_tx_ms);
    return true;
}

std::vector<std::uint8_t> Link::ExportSessionTicket() {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 0-RTT 票据按静态 PSK 重派生会话密钥；X25519 会话的密钥混入了
    // 临时共享密钥，无法从票据安全恢复，因此直接拒绝导出（不静默降级）。
    if (!m_secure_enabled || !m_session_keys_ready || m_conn_id == 0 || m_session_id == 0 ||
        m_config.session_ticket_lifetime_ms == 0 || !IsZeroX25519Key(m_x25519_public)) {
        return {};
    }
    SessionTicket ticket;
    ticket.conn_id = m_conn_id;
    ticket.session_id = m_session_id;
    const std::uint64_t now = NowMs();
    ticket.issued_ms = now;
    ticket.expires_ms = now + m_config.session_ticket_lifetime_ms;
    std::memcpy(ticket.client_nonce, m_client_nonce, kHandshakeNonceBytes);
    std::memcpy(ticket.server_nonce, m_server_nonce, kHandshakeNonceBytes);
    std::uint32_t tx_next = m_tx_wire_seq + 1;
    if (tx_next == 0) {
        tx_next = 1;
    }
    if (m_is_listener) {
        ticket.client_next_wire_seq = NextWireSeq(m_data_rx_window);
        ticket.server_next_wire_seq = tx_next;
    } else {
        ticket.client_next_wire_seq = tx_next;
        ticket.server_next_wire_seq = NextWireSeq(m_data_rx_window);
    }
    std::vector<std::uint8_t> ticket_bytes;
    if (!EncodeSessionTicket(ticket, m_psk, &ticket_bytes)) {
        return {};
    }
    ++m_secure_stats.tickets_exported;
    if (m_is_listener) {
        CacheServerSession();
    }
    return ticket_bytes;
}

bool Link::Resume(const std::vector<std::uint8_t>& ticket_bytes) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_secure_enabled) {
            ++m_secure_stats.tickets_rejected;
            return false;
        }
        SessionTicket ticket;
        if (!DecodeSessionTicket(ticket_bytes.data(), ticket_bytes.size(), m_psk, &ticket)) {
            ++m_secure_stats.tickets_rejected;
            return false;
        }
        const std::uint64_t now = NowMs();
        if (ticket.expires_ms <= now) {
            ++m_secure_stats.tickets_rejected;
            return false;
        }
        if (!m_socket.IsOpen() || (!m_is_listener && !m_peer_configured)) {
            ++m_secure_stats.tickets_rejected;
            return false;
        }
        if (m_state == LinkState::kConnected || m_state == LinkState::kConnecting) {
            ++m_secure_stats.tickets_rejected;
            return false;
        }

        m_conn_id = ticket.conn_id;
        m_session_id = ticket.session_id;
        std::memcpy(m_client_nonce, ticket.client_nonce, kHandshakeNonceBytes);
        std::memcpy(m_server_nonce, ticket.server_nonce, kHandshakeNonceBytes);
        if (m_is_listener) {
            m_tx_direction = SecureDirection::kServerToClient;
            m_rx_direction = SecureDirection::kClientToServer;
            m_tx_wire_seq = ticket.server_next_wire_seq - 1;
            m_data_rx_window.InitializeBefore(ticket.client_next_wire_seq);
            m_have_peer = false;
            m_peer = sockaddr_storage{};
            m_peer_len = 0;
        } else {
            m_tx_direction = SecureDirection::kClientToServer;
            m_rx_direction = SecureDirection::kServerToClient;
            m_tx_wire_seq = ticket.client_next_wire_seq - 1;
            m_data_rx_window.InitializeBefore(ticket.server_next_wire_seq);
        }
        DeriveSessionKey(m_psk, m_client_nonce, m_server_nonce, m_tx_direction, m_tx_key);
        DeriveSessionKey(m_psk, m_client_nonce, m_server_nonce, m_rx_direction, m_rx_key);
        m_session_keys_ready = true;
        m_state = LinkState::kConnected;
        m_resumed = true;
        m_resume_epoch = !m_is_listener;
        m_peer_resume_epoch_seen = false;
        m_send_resume_ack = false;
        m_have_retired_peer = false;
        m_last_rx_ms = now;
        m_next_ack_tick_ms = now + m_config.ack_interval_ms;
        m_next_heartbeat_ms = now + m_config.heartbeat_interval_ms;
        ResetApplicationChannels();
        ResetPmtud(now);
        ++m_secure_stats.resumptions;
        PushConnectedEvent();
    }
    // Resume 是同步 API：调用方不会立刻跑 RunOnce，所以这里先把事件派发掉
    // （基线在锁内同步回调，语义等价）。回调里 Send*/Close 都安全。
    DispatchEvents();
    return true;
}

void Link::CacheServerSession() {
    // 与 ExportSessionTicket 同一策略：只缓存纯 PSK 会话，避免
    // 0-RTT 恢复把 X25519 会话降级成静态 PSK。
    if (!m_is_listener || !m_secure_enabled || !m_session_keys_ready || m_conn_id == 0 ||
        m_session_id == 0 || m_config.session_ticket_lifetime_ms == 0 ||
        !IsZeroX25519Key(m_x25519_public)) {
        return;
    }
    CachedSession entry;
    entry.conn_id = m_conn_id;
    entry.session_id = m_session_id;
    entry.local_port = m_socket.local_port();
    DerivePskFingerprint(m_psk, entry.psk_fingerprint);
    std::memcpy(entry.client_nonce, m_client_nonce, kHandshakeNonceBytes);
    std::memcpy(entry.server_nonce, m_server_nonce, kHandshakeNonceBytes);
    std::uint32_t next = m_tx_wire_seq + 1;
    if (next == 0) {
        next = 1;
    }
    entry.server_next_wire_seq = next;
    entry.client_rx_window = m_data_rx_window;
    const std::uint64_t now = NowMs();
    entry.expires_ms = now + m_config.session_ticket_lifetime_ms;
    std::lock_guard<std::mutex> cache_lock(g_session_cache_mutex);
    PurgeExpiredSessionsLocked(now);
    // insert_or_assign 直接移动整条会话，省掉 operator[] 的默认构造 + 赋值拷贝。
    g_session_cache.insert_or_assign(entry.conn_id, std::move(entry));
}

bool Link::TryAdoptCachedSession(const std::uint8_t* packet, std::size_t bytes,
                                 const FrameHeader& outer, const sockaddr_storage& from,
                                 socklen_t from_len, std::vector<std::uint8_t>* inner) {
    if (!m_is_listener || !m_secure_enabled || outer.conn_id == 0 || inner == nullptr) {
        return false;
    }
    CachedSession entry;
    {
        std::lock_guard<std::mutex> cache_lock(g_session_cache_mutex);
        const std::uint64_t now = NowMs();
        PurgeExpiredSessionsLocked(now);
        auto it = g_session_cache.find(outer.conn_id);
        if (it == g_session_cache.end()) {
            return false;
        }
        if (it->second.expires_ms <= now) {
            // 惰性删除自己：批量清理被节流时，过期条目不会长期占着缓存。
            g_session_cache.erase(it);
            return false;
        }
        if (it->second.local_port != m_socket.local_port()) {
            return false;
        }
        entry = it->second;
    }
    std::uint8_t fingerprint[8];
    DerivePskFingerprint(m_psk, fingerprint);
    if (std::memcmp(fingerprint, entry.psk_fingerprint, sizeof(fingerprint)) != 0) {
        return false;
    }
    std::uint8_t rx_key[kChaCha20KeyBytes];
    std::uint8_t tx_key[kChaCha20KeyBytes];
    DeriveSessionKey(m_psk, entry.client_nonce, entry.server_nonce,
                     SecureDirection::kClientToServer, rx_key);
    DeriveSessionKey(m_psk, entry.client_nonce, entry.server_nonce,
                     SecureDirection::kServerToClient, tx_key);
    ReplayWindow trial_window = entry.client_rx_window;
    OpenStatus status = OpenStatus::kMalformed;
    if (!OpenFrame(rx_key, SecureDirection::kClientToServer, &trial_window, packet, bytes, inner,
                   &status)) {
        if (status == OpenStatus::kAuthFailed) {
            ++m_secure_stats.auth_failures;
        } else if (status == OpenStatus::kReplay) {
            ++m_secure_stats.replay_drops;
        } else {
            ++m_secure_stats.malformed_frames;
        }
        return false;
    }
    // 认证成功后才提交状态，避免伪造包劫持会话。
    m_conn_id = entry.conn_id;
    m_session_id = entry.session_id;
    std::memcpy(m_client_nonce, entry.client_nonce, kHandshakeNonceBytes);
    std::memcpy(m_server_nonce, entry.server_nonce, kHandshakeNonceBytes);
    std::memcpy(m_rx_key, rx_key, kChaCha20KeyBytes);
    std::memcpy(m_tx_key, tx_key, kChaCha20KeyBytes);
    m_tx_direction = SecureDirection::kServerToClient;
    m_rx_direction = SecureDirection::kClientToServer;
    m_tx_wire_seq = entry.server_next_wire_seq > 0 ? entry.server_next_wire_seq - 1 : 0;
    m_data_rx_window = trial_window;
    m_session_keys_ready = true;
    m_state = LinkState::kConnected;
    m_resumed = true;
    m_resume_epoch = false;
    m_peer_resume_epoch_seen = true;  // 本函数已重置过通道状态。
    m_send_resume_ack = true;
    m_have_retired_peer = false;
    m_last_rx_ms = NowMs();
    m_next_ack_tick_ms = m_last_rx_ms + m_config.ack_interval_ms;
    m_next_heartbeat_ms = m_last_rx_ms + m_config.heartbeat_interval_ms;
    UpdatePeerAddress(from, from_len);
    ResetApplicationChannels();
    ResetPmtud(m_last_rx_ms);
    ++m_secure_stats.resumptions;
    {
        std::lock_guard<std::mutex> cache_lock(g_session_cache_mutex);
        auto it = g_session_cache.find(entry.conn_id);
        if (it != g_session_cache.end()) {
            it->second.client_rx_window = trial_window;
        }
    }
    PushConnectedEvent();
    return true;
}

void Link::ClearSessionCache() {
    std::lock_guard<std::mutex> cache_lock(g_session_cache_mutex);
    g_session_cache.clear();
    g_session_cache_last_purge_ms = 0;
}

SendStatus Link::TrySendStream(std::uint8_t channel, const void* data, std::size_t bytes,
                               std::uint32_t dep_seq) {
    SendStatus status = SendStatus::kError;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != LinkState::kConnected) {
            return SendStatus::kError;
        }
        ReliableChannel* target = GetOrCreateReliable(channel);
        if (target == nullptr) {
            return SendStatus::kError;
        }
        status = target->TrySend(static_cast<const std::uint8_t*>(data), bytes, dep_seq);
    }
    if (status != SendStatus::kOk) {
        return status;  // WouldBlock：窗口满，没有帧入队，不需要 drain。
    }
    // 锁外把队列里的帧真正发出去（可能与其他发送线程合并成一批）。
    return DrainTx() ? SendStatus::kOk : SendStatus::kError;
}

bool Link::SendStream(std::uint8_t channel, const void* data, std::size_t bytes,
                      std::uint32_t dep_seq) {
    return TrySendStream(channel, data, bytes, dep_seq) == SendStatus::kOk;
}

bool Link::ConcurrentSend(std::uint8_t channel, const void* data, std::size_t bytes,
                          std::uint32_t dep_seq) {
    // 显式多线程入口：与 SendStream 同一路径（内部发送队列保证串行化）。
    return SendStream(channel, data, bytes, dep_seq);
}

bool Link::SendDatagram(std::uint8_t channel, const void* data, std::size_t bytes,
                        std::uint32_t dep_seq) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != LinkState::kConnected) {
            return false;
        }
        UnreliableChannel* target = GetOrCreateUnreliable(channel);
        if (target == nullptr) {
            return false;
        }
        queued = target->Send(static_cast<const std::uint8_t*>(data), bytes, dep_seq);
    }
    if (!queued) {
        return false;
    }
    return DrainTx();
}

bool Link::SendVideoFrame(std::uint32_t frame_id, bool key, const void* data,
                           std::size_t bytes) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != LinkState::kConnected) {
            return false;
        }
        queued = m_video->SendFrame(frame_id, key, static_cast<const std::uint8_t*>(data), bytes);
    }
    if (!queued) {
        return false;
    }
    return DrainTx();
}

bool Link::SendBarrier(std::uint32_t barrier_seq) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != LinkState::kConnected) {
            return false;
        }
        FrameHeader header;
        header.type = FrameType::kBarrier;
        header.channel = 0;
        header.seq = barrier_seq;
        queued = SendControl(header, nullptr, nullptr, 0);
    }
    if (!queued) {
        return false;
    }
    return DrainTx();
}

ReliableChannel::Stats Link::reliable_stats(std::uint8_t channel) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_reliable.find(channel);
    if (it == m_reliable.end()) {
        return {};
    }
    return it->second->stats();
}

UnreliableChannel::Stats Link::unreliable_stats(std::uint8_t channel) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_unreliable.find(channel);
    if (it == m_unreliable.end()) {
        return {};
    }
    return it->second->stats();
}

VideoChannel::Stats Link::video_stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_video->stats();
}

CongestionStats Link::congestion_stats(std::uint8_t channel) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_reliable.find(channel);
    if (it == m_reliable.end()) {
        return {};
    }
    return it->second->congestion_stats();
}

LinkStats Link::StatsUnlocked() const {
    LinkStats snapshot = m_stats;
    for (const auto& entry : m_reliable) {
        const ReliableChannel& channel = *entry.second;
        const ReliableChannel::Stats reliable = channel.stats();
        const CongestionStats congestion = channel.congestion_stats();
        snapshot.rtt_ms = std::max(snapshot.rtt_ms, reliable.last_rtt_ms);
        snapshot.srtt_ms = std::max(snapshot.srtt_ms, reliable.srtt_ms);
        snapshot.rttvar_ms = std::max(snapshot.rttvar_ms, reliable.rttvar_ms);
        snapshot.pto_ms = std::max(snapshot.pto_ms, reliable.pto_ms);
        snapshot.cwnd_packets += congestion.cwnd_packets;
        snapshot.ssthresh_packets += congestion.ssthresh_packets;
        snapshot.inflight += reliable.inflight;
        snapshot.retransmits += reliable.retransmits;
        snapshot.loss_events += reliable.loss_events;
        snapshot.flow_control_blocked += reliable.flow_control_blocked;
        snapshot.max_data_sent += reliable.max_data_sent;
        snapshot.max_data_received += reliable.max_data_received;
    }
    snapshot.bandwidth_bps = BandwidthEstimateUnlocked();
    snapshot.loss_rate = LossRateUnlocked();
    return snapshot;
}

LinkStats Link::Stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return StatsUnlocked();
}

std::string Link::StatsJson() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return LinkStatsToJson(StatsUnlocked());
}

std::uint64_t Link::BandwidthEstimateUnlocked() const {
    std::uint64_t total_bps = 0;
    for (const auto& entry : m_reliable) {
        total_bps += entry.second->bandwidth_stats().delivery_rate_bps;
    }
    return total_bps;
}

std::uint64_t Link::BandwidthEstimate() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return BandwidthEstimateUnlocked();
}

double Link::LossRateUnlocked() const {
    std::uint64_t acked = 0;
    std::uint64_t lost = 0;
    for (const auto& entry : m_reliable) {
        const BandwidthStats stats = entry.second->bandwidth_stats();
        acked += stats.acked_packets;
        lost += stats.lost_packets;
    }
    const std::uint64_t total = acked + lost;
    if (total == 0) {
        return 0.0;
    }
    return static_cast<double>(lost) / static_cast<double>(total);
}

double Link::LossRate() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return LossRateUnlocked();
}

void Link::MaybeReportBandwidth(std::uint64_t now_ms) {
    if (!on_bandwidth) {
        return;
    }
    if (m_last_abr_ms != 0 && now_ms >= m_last_abr_ms &&
        now_ms - m_last_abr_ms < m_config.abr_interval_ms) {
        return;
    }
    m_last_abr_ms = now_ms;
    const std::uint64_t bitrate = BandwidthEstimateUnlocked();
    if (bitrate == 0) {
        return;
    }
    // 只有变化超过 10% 才回调，避免 ABR 在每个 tick 抖动。
    if (m_last_reported_bps != 0 && bitrate > m_last_reported_bps * 9 / 10 &&
        bitrate < m_last_reported_bps * 11 / 10) {
        return;
    }
    m_last_reported_bps = bitrate;
    PushBandwidthEvent(bitrate);
}

// ---------------------------------------------------------------------------
// PSK 认证加密
// ---------------------------------------------------------------------------

bool Link::SetPreSharedKey(const std::uint8_t* key, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return SetPreSharedKeyLocked(key, bytes);
}

bool Link::SetPreSharedKeyLocked(const std::uint8_t* key, std::size_t bytes) {
    // 调用方已持有 m_mutex（Open() 在锁内配置 PSK）。
    if (key == nullptr || bytes != kPskBytes) {
        return false;
    }
    std::memcpy(m_psk, key, kPskBytes);
    m_secure_enabled = true;
    ResetSecureSession();
    // 跨连接保留已见 client nonce：对端重启会用新 nonce，旧 HELLO 重放
    // 在时间戳窗口内也会被识别并拒绝。
    m_seen_client_nonces.clear();
    return true;
}

void Link::ResetSecureSession() {
    m_session_keys_ready = false;
    m_data_rx_window.Reset();
    m_handshake_rx_window.Reset();
    m_tx_wire_seq = 0;
    m_handshake_tx_seq = 1;
    m_cached_hello.clear();
    m_cached_hello_ack.clear();
    m_resume_epoch = false;
    m_resumed = false;
    m_peer_resume_epoch_seen = false;
    m_send_resume_ack = false;
    std::memset(m_client_nonce, 0, sizeof(m_client_nonce));
    std::memset(m_server_nonce, 0, sizeof(m_server_nonce));
    std::memset(m_tx_key, 0, sizeof(m_tx_key));
    std::memset(m_rx_key, 0, sizeof(m_rx_key));
    ClearX25519Ephemeral();
    std::memset(m_x25519_public, 0, sizeof(m_x25519_public));
}

bool Link::TimestampAcceptable(std::uint64_t timestamp_ms) const noexcept {
    if (m_config.handshake_replay_window_ms == 0) {
        return true;
    }
    const std::uint64_t now = WallClockMs();
    const std::uint64_t delta =
        now >= timestamp_ms ? now - timestamp_ms : timestamp_ms - now;
    return delta <= static_cast<std::uint64_t>(m_config.handshake_replay_window_ms);
}

bool Link::IsKnownClientNonce(const std::uint8_t* nonce) const noexcept {
    for (const auto& seen : m_seen_client_nonces) {
        if (std::memcmp(seen.data(), nonce, kHandshakeNonceBytes) == 0) {
            return true;
        }
    }
    return false;
}

void Link::RememberClientNonce(const std::uint8_t* nonce) {
    if (m_seen_client_nonces.size() >= kMaxRememberedClientNonces) {
        m_seen_client_nonces.erase(m_seen_client_nonces.begin());
    }
    std::array<std::uint8_t, kHandshakeNonceBytes> entry{};
    std::memcpy(entry.data(), nonce, kHandshakeNonceBytes);
    m_seen_client_nonces.push_back(entry);
}

bool Link::SendSecureHello() {
    if (m_cached_hello.empty()) {
        HelloBody body;
        body.session = m_session_id;
        std::memcpy(body.nonce, m_client_nonce, kHandshakeNonceBytes);
        std::memcpy(body.x25519_public, m_x25519_public, kX25519KeyBytes);
        body.timestamp_ms = WallClockMs();
        std::uint8_t raw[kHelloBodyBytes];
        const std::size_t raw_bytes =
            m_config.enable_x25519 ? kHelloBodyBytes : kLegacyHelloBodyBytes;
        if (!EncodeHelloBody(body, raw, raw_bytes)) {
            return false;
        }
        if (!SealHandshakeFrame(m_psk, SecureDirection::kClientToServer,
                                static_cast<std::uint8_t>(FrameType::kHello), m_session_id,
                                m_conn_id, m_handshake_tx_seq, raw, raw_bytes,
                                &m_cached_hello)) {
            return false;
        }
    }
    return SendRawPacket(m_cached_hello.data(), m_cached_hello.size());
}

bool Link::SendSecureHelloAck() {
    HelloAckBody body;
    body.session = m_session_id;
    std::memcpy(body.client_nonce, m_client_nonce, kHandshakeNonceBytes);
    std::memcpy(body.server_nonce, m_server_nonce, kHandshakeNonceBytes);
    std::memcpy(body.x25519_public, m_x25519_public, kX25519KeyBytes);
    body.timestamp_ms = WallClockMs();
    std::uint8_t raw[kHelloAckBodyBytes];
    // 回退纯 PSK 时用旧 52B 布局：既兼容旧对端，也让线格式与密钥模式一致。
    const std::size_t raw_bytes =
        IsZeroX25519Key(m_x25519_public) ? kLegacyHelloAckBodyBytes : kHelloAckBodyBytes;
    if (!EncodeHelloAckBody(body, raw, raw_bytes)) {
        return false;
    }
    if (!SealHandshakeFrame(m_psk, SecureDirection::kServerToClient,
                            static_cast<std::uint8_t>(FrameType::kHelloAck), m_session_id,
                            m_conn_id, m_handshake_tx_seq, raw, raw_bytes,
                            &m_cached_hello_ack)) {
        return false;
    }
    // 冗余份数：同一份缓存密文重发多次是幂等的（接收端按 wire seq 去重）。
    bool sent = false;
    const std::uint32_t copies = std::max<std::uint32_t>(1U, m_config.handshake_copies);
    for (std::uint32_t copy = 0; copy < copies; ++copy) {
        sent = SendRawPacket(m_cached_hello_ack.data(), m_cached_hello_ack.size()) || sent;
    }
    return sent;
}

bool Link::GenerateX25519KeyPair() {
    ClearX25519Ephemeral();
    X25519GeneratePrivateKey(m_x25519_private);
    if (!X25519PublicKeyFromPrivate(m_x25519_private, m_x25519_public)) {
        ClearX25519Ephemeral();
        std::memset(m_x25519_public, 0, sizeof(m_x25519_public));
        return false;
    }
    m_x25519_private_valid = true;
    return true;
}

void Link::ClearX25519Ephemeral() {
    SecureZero(m_x25519_private, sizeof(m_x25519_private));
    m_x25519_private_valid = false;
}

bool Link::DeriveX25519SessionKeys(const std::uint8_t* peer_public) {
    if (!m_x25519_private_valid || peer_public == nullptr) {
        return false;
    }
    std::uint8_t shared[kX25519KeyBytes];
    if (!X25519ComputeSharedSecret(m_x25519_private, peer_public, shared)) {
        // 低阶公钥：派生失败，不能退回 PSK（否则等于允许降级攻击）。
        SecureZero(shared, sizeof(shared));
        ClearX25519Ephemeral();
        return false;
    }
    DeriveSessionKeyWithX25519(m_psk, shared, m_client_nonce, m_server_nonce,
                               m_tx_direction, m_tx_key);
    DeriveSessionKeyWithX25519(m_psk, shared, m_client_nonce, m_server_nonce,
                               m_rx_direction, m_rx_key);
    SecureZero(shared, sizeof(shared));
    ClearX25519Ephemeral();
    return true;
}

bool Link::HandleSecureHello(const std::uint8_t* data, std::size_t bytes,
                             const FrameHeader& outer, const sockaddr_storage& from,
                             socklen_t from_len) {
    if (!m_is_listener && !(m_peer_configured && PeerMatches(from))) {
        ++m_stats.unknown_peer_frames;
        return false;
    }
    // 加密握手的 HELLO body 长度固定（旧端严格校验 46/78B），无法追加
    // caps；因此加密会话一律降级 32 位位图，避免破坏线格式兼容性。
    m_sack_ext = false;
    std::uint8_t inner_type = 0;
    std::uint32_t session = 0;
    std::uint32_t handshake_conn_id = 0;
    std::vector<std::uint8_t> body;
    OpenStatus status = OpenStatus::kMalformed;
    if (!OpenHandshakeFrame(m_psk, SecureDirection::kClientToServer, data, bytes, &inner_type,
                            &session, &handshake_conn_id, &body, &status)) {
        if (status == OpenStatus::kAuthFailed) {
            ++m_secure_stats.auth_failures;
        } else {
            ++m_secure_stats.malformed_frames;
        }
        return false;
    }
    if (inner_type != static_cast<std::uint8_t>(FrameType::kHello)) {
        ++m_secure_stats.malformed_frames;
        return false;
    }
    HelloBody hello;
    if (!DecodeHelloBody(body.data(), body.size(), &hello) || hello.session != session) {
        ++m_secure_stats.auth_failures;
        return false;
    }
    if (!TimestampAcceptable(hello.timestamp_ms)) {
        ++m_secure_stats.replay_drops;
        return false;
    }
    if (m_config.require_encryption && !m_config.allow_legacy_peer &&
        IsZeroX25519Key(hello.x25519_public)) {
        // 默认安全：旧端没有临时公钥 -> 拒绝。不回 HELLO_ACK，发起方按
        // 握手超时明确失败；绝不静默降级到无前向保密的纯 PSK。
        ++m_secure_stats.legacy_peer_rejections;
        return false;
    }
    const bool current_session =
        m_session_keys_ready && hello.session == m_session_id &&
        std::memcmp(hello.nonce, m_client_nonce, kHandshakeNonceBytes) == 0;
    if (current_session) {
        // HELLO_ACK 丢失后的幂等重传：重发缓存 ACK，不重置会话。
        ++m_secure_stats.handshake_retries;
        m_last_rx_ms = NowMs();
        if (!m_cached_hello_ack.empty()) {
            const std::uint32_t copies =
                std::max<std::uint32_t>(1U, m_config.handshake_copies);
            for (std::uint32_t copy = 0; copy < copies; ++copy) {
                (void)SendRawPacket(m_cached_hello_ack.data(), m_cached_hello_ack.size());
            }
        }
        return true;
    }
    if (IsKnownClientNonce(hello.nonce)) {
        // 已处理过的 client nonce：旧 HELLO 重放，拒绝并保持当前会话。
        ++m_secure_stats.replay_drops;
        return false;
    }
    if (m_have_peer && !PeerMatches(from)) {
        ++m_stats.unknown_peer_frames;
        return false;
    }
    // 新会话：先完成可能失败的 X25519 协商，再提交会话状态。否则低阶
    // 公钥会把 peer/nonce 缓存污染成半初始化状态，影响后续合法重连。
    std::uint8_t server_nonce[kHandshakeNonceBytes];
    SecureRandomBytes(server_nonce, kHandshakeNonceBytes);
    std::uint8_t tx_key[kChaCha20KeyBytes];
    std::uint8_t rx_key[kChaCha20KeyBytes];
    std::uint8_t server_public[kX25519KeyBytes] = {};
    if (m_config.enable_x25519 && !IsZeroX25519Key(hello.x25519_public)) {
        std::uint8_t private_key[kX25519KeyBytes];
        std::uint8_t shared[kX25519KeyBytes];
        X25519GeneratePrivateKey(private_key);
        const bool derived = X25519PublicKeyFromPrivate(private_key, server_public) &&
                             X25519ComputeSharedSecret(private_key, hello.x25519_public, shared);
        if (!derived) {
            // 不发送 ACK：对端会按握手超时失败，而不是静默降级。
            SecureZero(private_key, sizeof(private_key));
            ++m_secure_stats.auth_failures;
            return false;
        }
        DeriveSessionKeyWithX25519(m_psk, shared, hello.nonce, server_nonce,
                                   SecureDirection::kClientToServer, rx_key);
        DeriveSessionKeyWithX25519(m_psk, shared, hello.nonce, server_nonce,
                                   SecureDirection::kServerToClient, tx_key);
        SecureZero(shared, sizeof(shared));
        // 监听方发完 ACK 不再需要私钥；这里本地派生完就清零。
        SecureZero(private_key, sizeof(private_key));
        ++m_secure_stats.x25519_handshakes;
    } else {
        // 对端没有临时公钥（旧版本或显式回退）：保持原有纯 PSK 派生。
        DeriveSessionKey(m_psk, hello.nonce, server_nonce, SecureDirection::kClientToServer,
                         rx_key);
        DeriveSessionKey(m_psk, hello.nonce, server_nonce, SecureDirection::kServerToClient,
                         tx_key);
        ++m_secure_stats.psk_fallbacks;
    }
    // 新 nonce 允许握手 seq 从 1 重来；低阶公钥路径已在上面提前返回。
    m_handshake_rx_window.Reset();
    m_handshake_rx_window.Accept(outer.seq);
    RememberClientNonce(hello.nonce);
    m_peer = from;
    m_peer_len = from_len;
    m_have_peer = true;
    m_session_id = hello.session;
    m_conn_id = handshake_conn_id != 0 ? handshake_conn_id : RandomNonZeroU32();
    std::memcpy(m_client_nonce, hello.nonce, kHandshakeNonceBytes);
    std::memcpy(m_server_nonce, server_nonce, kHandshakeNonceBytes);
    std::memcpy(m_tx_key, tx_key, kChaCha20KeyBytes);
    std::memcpy(m_rx_key, rx_key, kChaCha20KeyBytes);
    std::memcpy(m_x25519_public, server_public, kX25519KeyBytes);
    m_x25519_private_valid = false;
    SecureZero(m_x25519_private, sizeof(m_x25519_private));
    m_tx_direction = SecureDirection::kServerToClient;
    m_rx_direction = SecureDirection::kClientToServer;
    m_session_keys_ready = true;
    SecureZero(tx_key, sizeof(tx_key));
    SecureZero(rx_key, sizeof(rx_key));
    m_data_rx_window.Reset();
    m_tx_wire_seq = 0;
    m_resume_epoch = false;
    m_resumed = false;
    m_peer_resume_epoch_seen = false;
    m_send_resume_ack = false;
    m_have_retired_peer = false;
    // 每个新会话的 HELLO_ACK 使用独立随机 seq，避免固定 nonce 重用。
    m_handshake_tx_seq = RandomNonZeroU32();
    ResetApplicationChannels();
    if (!SendSecureHelloAck()) {
        return false;
    }
    CacheServerSession();
    m_last_rx_ms = NowMs();
    if (m_state != LinkState::kConnected) {
        m_state = LinkState::kConnected;
        ++m_stats.handshakes;
        ++m_secure_stats.handshakes;
        ResetPmtud(m_last_rx_ms);
        PushConnectedEvent();
    }
    return true;
}

bool Link::HandleSecureHelloAck(const std::uint8_t* data, std::size_t bytes,
                                const FrameHeader& outer, const sockaddr_storage& from) {
    if (m_is_listener || !PeerMatches(from)) {
        ++m_stats.unknown_peer_frames;
        return false;
    }
    // 加密会话不协商 SACK 扩展（见 HandleSecureHello 的同名说明）。
    m_sack_ext = false;
    if (m_state == LinkState::kConnected) {
        // 冗余 HELLO_ACK 的第二份：握手已完成，静默忽略。
        return false;
    }
    if (m_state != LinkState::kConnecting) {
        ++m_stats.unknown_peer_frames;
        return false;
    }
    std::uint8_t inner_type = 0;
    std::uint32_t session = 0;
    std::uint32_t handshake_conn_id = 0;
    std::vector<std::uint8_t> body;
    OpenStatus status = OpenStatus::kMalformed;
    if (!OpenHandshakeFrame(m_psk, SecureDirection::kServerToClient, data, bytes, &inner_type,
                            &session, &handshake_conn_id, &body, &status)) {
        if (status == OpenStatus::kAuthFailed) {
            ++m_secure_stats.auth_failures;
        } else {
            ++m_secure_stats.malformed_frames;
        }
        return false;
    }
    if (inner_type != static_cast<std::uint8_t>(FrameType::kHelloAck)) {
        ++m_secure_stats.malformed_frames;
        return false;
    }
    HelloAckBody ack;
    if (!DecodeHelloAckBody(body.data(), body.size(), &ack) || ack.session != m_session_id ||
        std::memcmp(ack.client_nonce, m_client_nonce, kHandshakeNonceBytes) != 0) {
        // client nonce 不匹配：证书式绑定失败，可能是重放的旧 ACK 或错误 PSK。
        ++m_secure_stats.auth_failures;
        return false;
    }
    if (!TimestampAcceptable(ack.timestamp_ms)) {
        ++m_secure_stats.replay_drops;
        return false;
    }
    if (m_config.require_encryption && !m_config.allow_legacy_peer &&
        IsZeroX25519Key(ack.x25519_public)) {
        // 对端是旧端或显式纯 PSK：默认安全策略拒绝，直接让链路失败，
        // 而不是悄悄丢掉前向保密（allow_legacy_peer=true 才允许回退）。
        ++m_secure_stats.legacy_peer_rejections;
        m_security_error = SecurityError::kLegacyPeerRejected;
        Fail(SecurityErrorMessage(m_security_error));
        return false;
    }
    if (!m_handshake_rx_window.WouldAccept(outer.seq)) {
        ++m_secure_stats.replay_drops;
        return false;
    }
    m_handshake_rx_window.Accept(outer.seq);
    if (handshake_conn_id != 0) {
        m_conn_id = handshake_conn_id;
    }
    std::memcpy(m_server_nonce, ack.server_nonce, kHandshakeNonceBytes);
    m_tx_direction = SecureDirection::kClientToServer;
    m_rx_direction = SecureDirection::kServerToClient;
    if (m_config.enable_x25519 && !IsZeroX25519Key(ack.x25519_public)) {
        if (!DeriveX25519SessionKeys(ack.x25519_public)) {
            // 低阶公钥或临时私钥状态丢失：禁止降级回纯 PSK，直接失败。
            ++m_secure_stats.auth_failures;
            return false;
        }
        ++m_secure_stats.x25519_handshakes;
    } else {
        // 旧对端没有公钥：保持原有纯 PSK 派生（兼容旧服务端）。
        DeriveSessionKey(m_psk, m_client_nonce, m_server_nonce, m_tx_direction, m_tx_key);
        DeriveSessionKey(m_psk, m_client_nonce, m_server_nonce, m_rx_direction, m_rx_key);
        std::memset(m_x25519_public, 0, sizeof(m_x25519_public));
        ClearX25519Ephemeral();
        ++m_secure_stats.psk_fallbacks;
    }
    m_session_keys_ready = true;
    m_data_rx_window.Reset();
    m_tx_wire_seq = 0;
    m_resume_epoch = false;
    m_resumed = false;
    m_peer_resume_epoch_seen = false;
    m_send_resume_ack = false;
    m_have_retired_peer = false;
    m_last_rx_ms = NowMs();
    if (m_state != LinkState::kConnected) {
        m_state = LinkState::kConnected;
        ++m_stats.handshakes;
        ++m_secure_stats.handshakes;
        ResetPmtud(m_last_rx_ms);
        PushConnectedEvent();
    }
    return true;
}

std::string LinkStatsToJson(const LinkStats& stats) {
    std::ostringstream out;
    out << '{';
    bool first = true;
    const auto emit = [&out, &first](const char* name, auto value) {
        if (!first) {
            out << ',';
        }
        first = false;
        out << '"' << name << '"' << ':' << value;
    };
    emit("frames_sent", stats.frames_sent);
    emit("frames_received", stats.frames_received);
    emit("bytes_sent", stats.bytes_sent);
    emit("bytes_received", stats.bytes_received);
    emit("invalid_frames", stats.invalid_frames);
    emit("unknown_peer_frames", stats.unknown_peer_frames);
    emit("send_errors", stats.send_errors);
    emit("recv_errors", stats.recv_errors);
    emit("poll_errors", stats.poll_errors);
    emit("handshakes", stats.handshakes);
    emit("hello_retransmits", stats.hello_retransmits);
    emit("heartbeats_sent", stats.heartbeats_sent);
    emit("acks_sent", stats.acks_sent);
    emit("barriers_received", stats.barriers_received);
    emit("timeouts", stats.timeouts);
    emit("conn_id_mismatch_frames", stats.conn_id_mismatch_frames);
    emit("stale_peer_frames", stats.stale_peer_frames);
    emit("peer_migrations", stats.peer_migrations);
    emit("pmtud_probes_sent", stats.pmtud_probes_sent);
    emit("pmtud_probes_received", stats.pmtud_probes_received);
    emit("pmtud_acks_received", stats.pmtud_acks_received);
    emit("pmtud_icmp_errors", stats.pmtud_icmp_errors);
    emit("pmtud_blackholes", stats.pmtud_blackholes);
    emit("rtt_ms", stats.rtt_ms);
    emit("srtt_ms", stats.srtt_ms);
    emit("rttvar_ms", stats.rttvar_ms);
    emit("pto_ms", stats.pto_ms);
    emit("cwnd_packets", stats.cwnd_packets);
    emit("ssthresh_packets", stats.ssthresh_packets);
    emit("inflight", stats.inflight);
    emit("loss", stats.loss_events);
    emit("retrans", stats.retransmits);
    emit("bandwidth_bps", stats.bandwidth_bps);
    emit("flow_control_blocked", stats.flow_control_blocked);
    emit("max_data_sent", stats.max_data_sent);
    emit("max_data_received", stats.max_data_received);
    out << ",\"loss_rate\":" << std::fixed << std::setprecision(4) << stats.loss_rate;
    out << '}';
    return out.str();
}

}  // namespace go2cpp::bento
