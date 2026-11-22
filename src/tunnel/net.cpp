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

#include "go2cpp/tunnel/net.hpp"

#include "go2cpp/platform/net_types.hpp"  // TCP_NODELAY / pollfd / iovec
#include "go2cpp/platform/socket_compat.hpp"  // 创建/关闭/等待/半关闭/选项
#include <cerrno>
#include <cstring>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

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
static PumpOutcome PumpOne(TcpConn* from, TcpConn* to) {
    PumpOutcome outcome;
    std::vector<char> buffer(32 * 1024);
    for (;;) {
        // 1 s 分片：超时只是「这段时间没数据」，不是连接故障。不能用 30 s
        // 单次超时当判据——请求发完到响应开始之间可以任意长（转码、冷查询）。
        const IoResult read = from->Read(buffer.data(), buffer.size(), 1000);
        if (read.eof) {
            outcome.clean_eof = true;
            return outcome;
        }
        if (read.error == ETIMEDOUT) {
            continue;
        }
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

bool RelayBytes(TcpConn& a, TcpConn& b, std::string* err) {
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
        const PumpOutcome outcome = PumpOne(&b, &a);
        FinishDirection(&a, outcome);
        if (outcome.failed) {
            // 反方向的阻塞点也要立刻释放。
            a.Shutdown();
            b.Shutdown();
        }
        record(outcome);
    });
    const PumpOutcome outcome = PumpOne(&a, &b);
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
                *err = "connect timeout " + host + ":" + std::to_string(port);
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
    return Ptr(new TcpConn(fd));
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
