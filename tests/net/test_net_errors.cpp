/**
 * @file tests/net/test_net_errors.cpp
 * @brief `go2cpp/go/net_error.hpp` 的契约 / 真实失败 / 跨平台判定测试。
 *
 * 覆盖：
 *   1. 5 个类型的字段与 `Message()` 格式（逐字对齐 Go 1.4 的 `Error()`）；
 *   2. `Timeout()` / `Temporary()` 的**真失败**验证——
 *      Linux：连接被拒（ECONNREFUSED）、读超时（EAGAIN）、写断管（EPIPE）；
 *      Windows：连接被拒（WSAECONNREFUSED）、读超时（WSAETIMEDOUT）；
 *   3. 跨平台码段判定：`FromWinSockError(10060/10061)` 在**任意平台**都判对，
 *      证明「Linux 上也能正确解释 Windows 错误码」；
 *   4. 桥接：所有类型可放进 `ErrorPtr`，`dynamic_cast<NetError*>` 成功，
 *      `IsTimeout()/IsTemporary()` 对非 net 类型退化为按 `Code()` 判定；
 *   5. `errors.Is` / `Unwrap` 链路可用（不另起错误体系）。
 */
#include "go2cpp/go/net_error.hpp"
#include "go2cpp/go/net.go.hpp"

#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorPtr;
using go2cpp::error::FromPosixErrno;
using go2cpp::error::FromWinSockError;
using go2cpp::go::net::AddrError;
using go2cpp::go::net::DNSError;
using go2cpp::go::net::InvalidAddrError;
using go2cpp::go::net::IsTemporary;
using go2cpp::go::net::IsTemporaryCode;
using go2cpp::go::net::IsTimeout;
using go2cpp::go::net::IsTimeoutCode;
using go2cpp::go::net::NetError;
using go2cpp::go::net::NewOpError;
using go2cpp::go::net::OpError;
using go2cpp::go::net::ParseError;

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* what, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("[FAIL] line %d: %s\n", line, what);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

// ---------------------------------------------------------------------------
// 平台 socket 小工具（只用于制造真实失败，不测 Socket 封装）
// ---------------------------------------------------------------------------

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidNative = INVALID_SOCKET;
int LastSocketError() { return ::WSAGetLastError(); }
void CloseNative(NativeSocket s) { ::closesocket(s); }
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidNative = -1;
int LastSocketError() { return errno; }
void CloseNative(NativeSocket s) { ::close(s); }
#endif

/** @brief 建一个监听 socket 并返回它绑定的端口；失败返回 0。 */
std::uint16_t BindEphemeral(NativeSocket& listener) {
    listener = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listener == kInvalidNative) {
        return 0;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        CloseNative(listener);
        return 0;
    }
    socklen_t length = sizeof(addr);
    if (::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
        CloseNative(listener);
        return 0;
    }
    return ::ntohs(addr.sin_port);
}

// ---------------------------------------------------------------------------
// 1) 结构化类型契约
// ---------------------------------------------------------------------------

void TestOpErrorContract() {
    auto cause = go2cpp::error::NewError("Connection refused",
                                         FromPosixErrno(ECONNREFUSED));
    ErrorPtr err = std::make_shared<const OpError>(
        "dial", "tcp", "127.0.0.1:80", cause);

    const auto* op = dynamic_cast<const OpError*>(err.get());
    CHECK(op != nullptr);
    CHECK(op->Op() == "dial");
    CHECK(op->Net() == "tcp");
    CHECK(op->Addr() == "127.0.0.1:80");
    CHECK(op->Err() == cause);
    // Go 1.4 格式："dial tcp 127.0.0.1:80: Connection refused"
    CHECK(op->Message() == "dial tcp 127.0.0.1:80: Connection refused");
    CHECK(op->Code() == FromPosixErrno(ECONNREFUSED));
    CHECK(op->Temporary());
    CHECK(!op->Timeout());
    CHECK(op->IsWrapping());
    CHECK(op->Unwrap() == cause);
    // 桥接：ErrorPtr 上可动态识别为 net.Error
    CHECK(dynamic_cast<const NetError*>(err.get()) != nullptr);
    CHECK(IsTemporary(err));
    CHECK(!IsTimeout(err));
}

void TestAddrErrorContract() {
    ErrorPtr err = std::make_shared<const AddrError>(
        "missing port in address", "127.0.0.1");
    const auto* addr = dynamic_cast<const AddrError*>(err.get());
    CHECK(addr != nullptr);
    CHECK(addr->Message() == "missing port in address 127.0.0.1");
    CHECK(addr->Code() == ErrorCode::kInvalidArgument);
    // Go 1.4 源码：AddrError 的 Timeout/Temporary 恒 false
    CHECK(!addr->Timeout());
    CHECK(!addr->Temporary());
    CHECK(!IsTimeout(err));
    CHECK(!IsTemporary(err));
}

void TestDNSErrorContract() {
    ErrorPtr err = std::make_shared<const DNSError>(
        "no such host", "example.invalid", "8.8.8.8", false);
    const auto* dns = dynamic_cast<const DNSError*>(err.get());
    CHECK(dns != nullptr);
    CHECK(dns->Name() == "example.invalid");
    CHECK(dns->Server() == "8.8.8.8");
    CHECK(!dns->IsTimeout());
    CHECK(dns->Code() == ErrorCode::kNotFound);
    CHECK(dns->Message() == "lookup example.invalid on 8.8.8.8: no such host");

    ErrorPtr timeout_err = std::make_shared<const DNSError>(
        "i/o timeout", "example.invalid", "", true);
    CHECK(IsTimeout(timeout_err));
    // Go 1.4：DNSError.Temporary() == IsTimeout
    CHECK(IsTemporary(timeout_err));
    CHECK(timeout_err->Code() == ErrorCode::kTimeout);
}

void TestParseAndInvalidAddr() {
    ErrorPtr parse = std::make_shared<const ParseError>(
        "IP address", "999.1.1.1");
    CHECK(parse->Message() == "invalid IP address: 999.1.1.1");
    CHECK(parse->Code() == ErrorCode::kFormatError);
    CHECK(!IsTimeout(parse));
    CHECK(!IsTemporary(parse));

    ErrorPtr invalid = std::make_shared<const InvalidAddrError>("bad address");
    CHECK(invalid->Message() == "bad address");
    CHECK(invalid->Code() == ErrorCode::kInvalidArgument);
    CHECK(!IsTimeout(invalid));
    CHECK(!IsTemporary(invalid));
}

// ---------------------------------------------------------------------------
// 1b) 桥接：MapSocketError → OpError（保留哨兵 + 新增 Timeout/Temporary）
// ---------------------------------------------------------------------------

void TestMapSocketErrorBridge() {
    using go2cpp::go::ErrClosed;
    using go2cpp::go::ErrDeadlineExceeded;
    using go2cpp::go::net::detail::MapSocketError;
    using go2cpp::go::net::LegacyNetError;

    // 超时：既有哨兵断言不能断，新的 IsTimeout 也必须成立。
    const go2cpp::go::error timeout_err = MapSocketError(ETIMEDOUT, "read", "tcp",
                                                         "127.0.0.1:80");
    CHECK(timeout_err != nullptr);
    CHECK(go2cpp::go::Is(timeout_err, ErrDeadlineExceeded()));
    CHECK(IsTimeout(timeout_err));
    CHECK(IsTemporary(timeout_err));

    // 结构化信息可取回：旧版出口内部仍是新版 OpError。
    const auto* legacy = dynamic_cast<const LegacyNetError*>(timeout_err.get());
    CHECK(legacy != nullptr);
    CHECK(legacy != nullptr && IsTimeout(legacy->Inner()));
    const auto* op = legacy == nullptr
                         ? nullptr
                         : dynamic_cast<const OpError*>(legacy->Inner().get());
    CHECK(op != nullptr);
    if (op != nullptr) {
        CHECK(op->Op() == "read");
        CHECK(op->Net() == "tcp");
        CHECK(op->Addr() == "127.0.0.1:80");
        CHECK(op->Code() == ErrorCode::kTimeout);
        CHECK(op->Message() == "read tcp 127.0.0.1:80: i/o timeout");
    }

    // 关闭：保留 ErrClosed 哨兵，且不算超时。
    const go2cpp::go::error closed_err = MapSocketError(EBADF, "close");
    CHECK(go2cpp::go::Is(closed_err, ErrClosed()));
    CHECK(!IsTimeout(closed_err));

    // 连接被拒：临时错误，文本保持原有格式。
    // Windows 的 WSAECONNREFUSED(10061) 与 CRT 的 ECONNREFUSED(100) 不同值，
    // 真实失败路径拿到的是前者。
#ifdef _WIN32
    constexpr int kRefusedCode = WSAECONNREFUSED;
#else
    constexpr int kRefusedCode = ECONNREFUSED;
#endif
    const go2cpp::go::error refused = MapSocketError(kRefusedCode, "dial");
    CHECK(IsTemporary(refused));
    CHECK(!IsTimeout(refused));
    CHECK(refused->Message() == "dial: connection refused");

    // 成功码不产生错误对象。
    CHECK(MapSocketError(0, "read") == nullptr);
}

// ---------------------------------------------------------------------------
// 2) 跨平台码段判定（任意平台都跑）
// ---------------------------------------------------------------------------

void TestCrossPlatformCodes() {
    // Windows 超时/拒绝码在 Linux 上也要判对（这是跨平台日志/协议互通的前提）
    const auto wsa_timeout = FromWinSockError(10060);  // WSAETIMEDOUT
    const auto wsa_refused = FromWinSockError(10061);  // WSAECONNREFUSED
    const auto wsa_wouldblock = FromWinSockError(10035);
    const auto wsa_cancelled = FromWinSockError(10004);  // WSAEINTR

    CHECK(IsTimeoutCode(wsa_timeout));
    CHECK(IsTimeoutCode(wsa_wouldblock));
    CHECK(IsTemporaryCode(wsa_refused));
    CHECK(IsTemporaryCode(wsa_timeout));
    CHECK(IsTemporaryCode(wsa_wouldblock));
    CHECK(IsTemporaryCode(wsa_cancelled));

    // POSIX 段：ETIMEDOUT / ECONNREFUSED / EAGAIN
    CHECK(IsTimeoutCode(FromPosixErrno(ETIMEDOUT)));
    CHECK(IsTimeoutCode(FromPosixErrno(EAGAIN)));
    CHECK(IsTemporaryCode(FromPosixErrno(ECONNREFUSED)));
    CHECK(IsTemporaryCode(FromPosixErrno(EPIPE)));
    // 显式取消不是临时错误
    CHECK(!IsTemporaryCode(ErrorCode::kCancelled));
    CHECK(IsTemporaryCode(ErrorCode::kTimeout));
    CHECK(!IsTimeoutCode(ErrorCode::kOk));

    // 非 net 的普通错误：IsTimeout/IsTemporary 退化为按 Code 判定
    ErrorPtr plain_timeout = go2cpp::error::NewError(
        "timed out", FromPosixErrno(ETIMEDOUT));
    CHECK(dynamic_cast<const NetError*>(plain_timeout.get()) == nullptr);
    CHECK(IsTimeout(plain_timeout));
    CHECK(IsTemporary(plain_timeout));
    CHECK(!IsTimeout(ErrorPtr{}));
    CHECK(!IsTemporary(ErrorPtr{}));
}

// ---------------------------------------------------------------------------
// 3) 真实失败：Linux
// ---------------------------------------------------------------------------

#ifndef _WIN32

/** @brief 连接一个刚关闭的本地端口 → ECONNREFUSED。 */
void TestRealConnectionRefused() {
    NativeSocket listener = kInvalidNative;
    const std::uint16_t port = BindEphemeral(listener);
    CHECK(port != 0);
    CloseNative(listener);  // 端口无监听者：后续 connect 必被拒

    const NativeSocket client = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(client != kInvalidNative);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    const int rc = ::connect(client, reinterpret_cast<sockaddr*>(&addr),
                             sizeof(addr));
    const int saved = LastSocketError();
    CloseNative(client);
    CHECK(rc != 0);
    CHECK(saved == ECONNREFUSED);

    ErrorPtr err = NewOpError("dial", "tcp", "127.0.0.1:" + std::to_string(port),
                              saved, std::strerror(saved));
    CHECK(IsTemporary(err));   // 对端没起来：可能稍后重试
    CHECK(!IsTimeout(err));
    CHECK(err->Code() == FromPosixErrno(ECONNREFUSED));
    CHECK(dynamic_cast<const OpError*>(err.get()) != nullptr);
}

/** @brief 对端不发数据 + SO_RCVTIMEO → EAGAIN（读超时）。 */
void TestRealReadTimeout() {
    int pair[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    timeval tv{};
    tv.tv_usec = 50 * 1000;  // 50ms
    CHECK(::setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);

    char buffer[8];
    const ssize_t rc = ::recv(pair[0], buffer, sizeof(buffer), 0);
    const int saved = LastSocketError();
    ::close(pair[0]);
    ::close(pair[1]);
    CHECK(rc < 0);
    CHECK(saved == EAGAIN || saved == EWOULDBLOCK);

    ErrorPtr err = NewOpError("read", "tcp", "127.0.0.1:0", saved,
                              std::strerror(saved));
    CHECK(IsTimeout(err));
    CHECK(IsTemporary(err));
    CHECK(err->Code() == FromPosixErrno(saved));
}

/** @brief 对端关闭后写 → EPIPE（临时错误，可重连）。 */
void TestRealBrokenPipe() {
    int pair[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    ::close(pair[1]);  // 对端消失
    char byte = 'x';
    const ssize_t rc = ::send(pair[0], &byte, 1, MSG_NOSIGNAL);
    const int saved = LastSocketError();
    ::close(pair[0]);
    CHECK(rc < 0);
    CHECK(saved == EPIPE || saved == ECONNRESET);

    ErrorPtr err = NewOpError("write", "unix", "", saved, std::strerror(saved));
    CHECK(IsTemporary(err));
    CHECK(!IsTimeout(err));
}

#endif  // !_WIN32

// ---------------------------------------------------------------------------
// 4) 真实失败：Windows
// ---------------------------------------------------------------------------

#ifdef _WIN32

void TestRealConnectionRefused() {
    WSADATA data{};
    CHECK(::WSAStartup(MAKEWORD(2, 2), &data) == 0);
    NativeSocket listener = kInvalidNative;
    const std::uint16_t port = BindEphemeral(listener);
    CHECK(port != 0);
    CloseNative(listener);

    const NativeSocket client = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(client != kInvalidNative);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    const int rc = ::connect(client, reinterpret_cast<sockaddr*>(&addr),
                             sizeof(addr));
    const int saved = LastSocketError();
    CloseNative(client);
    CHECK(rc == SOCKET_ERROR);
    CHECK(saved == WSAECONNREFUSED);

    ErrorPtr err = NewOpError("dial", "tcp", "127.0.0.1:" + std::to_string(port),
                              saved, "connect refused");
    CHECK(IsTemporary(err));
    CHECK(!IsTimeout(err));
    CHECK(err->Code() == FromWinSockError(WSAECONNREFUSED));
    ::WSACleanup();
}

void TestRealReadTimeout() {
    WSADATA data{};
    CHECK(::WSAStartup(MAKEWORD(2, 2), &data) == 0);
    NativeSocket listener = kInvalidNative;
    const std::uint16_t port = BindEphemeral(listener);
    CHECK(port != 0);
    CHECK(::listen(listener, 1) == 0);

    const NativeSocket client = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    CHECK(::connect(client, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    const NativeSocket server = ::accept(listener, nullptr, nullptr);
    CHECK(server != kInvalidNative);

    // 服务端不发数据，客户端 50ms 读超时
    DWORD timeout_ms = 50;
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    char buffer[8];
    const int rc = ::recv(client, buffer, sizeof(buffer), 0);
    const int saved = LastSocketError();
    CloseNative(server);
    CloseNative(client);
    CloseNative(listener);
    CHECK(rc == SOCKET_ERROR);
    CHECK(saved == WSAETIMEDOUT || saved == WSAEWOULDBLOCK);

    ErrorPtr err = NewOpError("read", "tcp", "127.0.0.1:" + std::to_string(port),
                              saved, "recv timed out");
    CHECK(IsTimeout(err));
    CHECK(IsTemporary(err));
    ::WSACleanup();
}

#endif  // _WIN32

}  // namespace

int main() {
    std::printf("== net_error tests (%s) ==\n",
#ifdef _WIN32
                "windows"
#else
                "posix"
#endif
    );

    TestOpErrorContract();
    TestAddrErrorContract();
    TestDNSErrorContract();
    TestParseAndInvalidAddr();
    TestCrossPlatformCodes();
    TestMapSocketErrorBridge();
    TestRealConnectionRefused();
    TestRealReadTimeout();
#ifndef _WIN32
    TestRealBrokenPipe();
#endif

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
