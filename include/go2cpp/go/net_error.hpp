/**
 * @file net_error.hpp
 * @brief Go `net` 包的结构化错误类型（对应 Go 1.4 的 `net.OpError` 等）。
 *
 * ## 定位
 * `go2cpp::net::Socket` 把系统调用失败压成 `{transferred, errno}`，本文件把
 * 那个 `errno` 抬成**可被调用方程序化判断**的错误对象：
 *
 * ```cpp
 * auto r = conn->Read(buf, sizeof(buf));
 * if (r.err && go::net::IsTimeout(r.err)) {
 *     // 重试或放弃，而不是解析字符串
 * }
 * ```
 *
 * 对应 Go 1.4 的 5 个错误类型 + `net.Error` 接口（`Timeout()` / `Temporary()`）。
 * Go 1.4 **没有** `OpError.Source`（Go 1.17 才加），这里的字段与 go14 源码逐字对齐。
 *
 * ## 与 Error 模块的关系（关键）
 * 所有类型都派生自 `go2cpp::error::Error`，因此可以直接放进 `ErrorPtr`
 * 与既有的 `go::error` / `errors.Is` 体系互操作——**不另起一套错误体系**。
 * `NetError` 是 Go `net.Error` 接口的 C++ 对应物：只有它带
 * `Timeout()` / `Temporary()`，调用方用 `dynamic_cast` 或下面的
 * `IsTimeout()` / `IsTemporary()` 自由函数统一判断。
 *
 * ## 边界与陷阱
 * - `AddrError` / `ParseError` / `InvalidAddrError` 的 `Timeout()` 与
 *   `Temporary()` **恒为 false**，这是 Go 1.4 源码的行为，不是没实现；
 * - `DNSError` 的 `Temporary()` 在 Go 1.4 里等于 `IsTimeout`（现代 Go 已改），
 *   这里保持 go14 语义；
 * - `Timeout()` / `Temporary()` 都沿 `Unwrap()` 链**递归**到底层原因，
 *   因为 Go 1.4 的 `OpError` 就是把判断委托给 `Err`。
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#pragma once

#include "go2cpp/error/code.hpp"
#include "go2cpp/error/error.hpp"
#include "go2cpp/error/legacy.hpp"

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace go2cpp::go::net {

using ::go2cpp::error::Error;
using ::go2cpp::error::ErrorCode;
using ::go2cpp::error::ErrorPtr;
using ::go2cpp::error::FromPosixErrno;
using ::go2cpp::error::FromWinSockError;
using ::go2cpp::error::kPosixErrnoBase;
using ::go2cpp::error::kPosixErrnoMax;
using ::go2cpp::error::kWinSockBase;
using ::go2cpp::error::kWinSockMax;
using ::go2cpp::error::kWinSockOffset;

// ---------------------------------------------------------------------------
// 错误码 → 超时 / 临时 判定
// ---------------------------------------------------------------------------

/**
 * @brief 该错误码是否表示「超时」。
 *
 * @param code [in] 任意错误码；内置语义码、POSIX errno 段、Winsock 段都接受。
 * @return true 表示调用方应把它当超时处理（`net.Error.Timeout()`）。
 *
 * ## 涵盖
 * - 语义码 `kTimeout`；
 * - POSIX：`ETIMEDOUT` / `EAGAIN` / `EWOULDBLOCK` / `EINPROGRESS` / `EALREADY`；
 * - Winsock：`WSAETIMEDOUT(10060)` / `WSAEWOULDBLOCK(10035)` /
 *   `WSAEINPROGRESS(10037)` / `WSAEALREADY(10036)`。
 *
 * ## 为什么不用 switch
 * Linux 上 `EAGAIN == EWOULDBLOCK`，写成两个 `case` 会重复定义编译失败。
 */
constexpr bool IsTimeoutCode(ErrorCode code) noexcept {
    if (code == ErrorCode::kTimeout) {
        return true;
    }
    const auto raw = static_cast<std::int32_t>(code);
    if (raw > kPosixErrnoBase && raw <= kPosixErrnoMax) {
        const int e = raw - kPosixErrnoBase;
        return e == ETIMEDOUT || e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS ||
               e == EALREADY;
    }
    if (raw > kWinSockBase && raw <= kWinSockMax) {
        const int wsa = raw - kWinSockBase + kWinSockOffset;
        return wsa == 10060 || wsa == 10035 || wsa == 10037 || wsa == 10036;
    }
    return false;
}

/**
 * @brief 该错误码是否表示「临时失败」（重试可能成功）。
 *
 * @param code [in] 任意错误码。
 * @return true 表示可按退避重试；false 表示重试无用（参数错、权限、已取消等）。
 *
 * ## 涵盖
 * - 语义码：`kTimeout` / `kUnavailable` / `kResourceExhausted` / `kWouldBlock`；
 * - **显式 `kCancelled` 返回 false**——上下文取消是调用方主动放弃，重试没有意义，
 *   这一点 Go 的 `net.Error.Temporary` 与 `context.Canceled` 的语义一致；
 * - POSIX：`ECONNRESET` / `ECONNABORTED` / `ECONNREFUSED` / `EPIPE` /
 *   `EAGAIN` / `EWOULDBLOCK` / `ETIMEDOUT` / `EINPROGRESS` / `EALREADY` /
 *   `EHOSTUNREACH` / `ENETUNREACH` / `ENETDOWN` / `ENOTCONN` / `EINTR`；
 * - Winsock：上述 errno 的对应值（10054/10053/10061/10060/10035/10037/10036/
 *   10065/10051/10050/10057/10055/10004）。
 */
constexpr bool IsTemporaryCode(ErrorCode code) noexcept {
    if (code == ErrorCode::kCancelled) {
        // 主动取消不是「暂时不可用」：重试只会再次被取消。
        return false;
    }
    if (code == ErrorCode::kTimeout || code == ErrorCode::kUnavailable ||
        code == ErrorCode::kResourceExhausted || code == ErrorCode::kWouldBlock) {
        return true;
    }
    const auto raw = static_cast<std::int32_t>(code);
    if (raw > kPosixErrnoBase && raw <= kPosixErrnoMax) {
        const int e = raw - kPosixErrnoBase;
        return e == ECONNRESET || e == ECONNABORTED || e == ECONNREFUSED || e == EPIPE ||
               e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT || e == EINPROGRESS ||
               e == EALREADY || e == EHOSTUNREACH || e == ENETUNREACH || e == ENETDOWN ||
               e == ENOTCONN || e == EINTR;
    }
    if (raw > kWinSockBase && raw <= kWinSockMax) {
        const int wsa = raw - kWinSockBase + kWinSockOffset;
        return wsa == 10054 || wsa == 10053 || wsa == 10061 || wsa == 10060 ||
               wsa == 10035 || wsa == 10037 || wsa == 10036 || wsa == 10065 ||
               wsa == 10051 || wsa == 10050 || wsa == 10057 || wsa == 10055 ||
               wsa == 10004;
    }
    return false;
}

// ---------------------------------------------------------------------------
// net.Error 接口
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `net.Error` 接口：`error` + `Timeout()` + `Temporary()`。
 *
 * @details 只有 net 包的这 5 个类型派生自它。调用方拿到 `ErrorPtr` 后若想
 *          按「超时/临时」分流，应使用 `IsTimeout()` / `IsTemporary()`
 *          自由函数——它们对非 `NetError` 也会退化为按 `Code()` 判定。
 */
class NetError : public Error {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.NetError", ::go2cpp::error::Error)

    /// @brief 对应 `net.Error.Timeout()`。
    [[nodiscard]] virtual bool Timeout() const noexcept = 0;
    /// @brief 对应 `net.Error.Temporary()`。
    [[nodiscard]] virtual bool Temporary() const noexcept = 0;
};

// 前置声明：定义在下方（OpError 的 Timeout/Temporary 需要调用它们）。
/// @brief 判断 Timeout 是否成立。
[[nodiscard]] inline bool IsTimeout(const ErrorPtr& err) noexcept;
/// @brief 判断 Temporary 是否成立。
[[nodiscard]] inline bool IsTemporary(const ErrorPtr& err) noexcept;

// ---------------------------------------------------------------------------
// OpError
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `*net.OpError`：一次网络操作失败的上下文。
 *
 * @details 字段与 Go 1.4 逐字对齐——`Op` / `Net` / `Addr` / `Err`。
 *          **没有 `Source`**（Go 1.17 才引入）。
 *
 * ## 定位
 * 所有 `Dial` / `Listen` / `Read` / `Write` 失败的统一载体。`Op` 说「哪个动作」、
 * `Net` 说「哪个协议」、`Addr` 说「对哪个地址」、`Err` 说「底层为什么失败」。
 * 缺了它，调用方只能拿到一句 `"read: Connection timed out"` 字符串，无法区分
 * 「重试一次」与「换个地址」。
 *
 * ## 并发/失败语义
 * - 构造后不可变，可跨线程共享（`ErrorPtr` 是 `shared_ptr<const Error>`）；
 * - `Timeout()` / `Temporary()` 沿 `Err` 递归，`Err` 为空时恒为 false；
 * - `Code()` 透传底层 `Err` 的码；`Err` 为空时退化为 `kIOError`。
 */
class OpError final : public NetError {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.OpError", NetError)

    /**
     * @brief 构造一次操作失败。
     * @param op [in] 动作名（"dial"/"listen"/"read"/"write"/"accept"/"close"）；
     *        为空时 `Message()` 以 `: ` 开头。
     * @param net [in] 网络类型（"tcp"/"udp"/"unix"）；可为空。
     * @param addr [in] 对端/本端地址文本（已格式化）；可为空。
     * @param err [in] 底层原因；**可为空**（此时 `Timeout()`/`Temporary()` 为 false）。
     */
    OpError(std::string op, std::string net, std::string addr, ErrorPtr err,
            ErrorCode code = ErrorCode::kUnknown)
        : m_op(std::move(op)),
          m_net(std::move(net)),
          m_addr(std::move(addr)),
          m_err(std::move(err)),
          m_code(code) {}

    /// @brief 动作名，对应 `OpError.Op`。
    [[nodiscard]] const std::string& Op() const noexcept { return m_op; }
    /// @brief 网络类型，对应 `OpError.Net`。
    [[nodiscard]] const std::string& Net() const noexcept { return m_net; }
    /// @brief 地址文本，对应 `OpError.Addr.String()`；未连接时为空。
    [[nodiscard]] const std::string& Addr() const noexcept { return m_addr; }
    /// @brief 底层原因，对应 `OpError.Err`。
    [[nodiscard]] const ErrorPtr& Err() const noexcept { return m_err; }

    [[nodiscard]] std::string Message() const override {
        std::string text = m_op;
        if (!m_net.empty()) {
            text += ' ';
            text += m_net;
        }
        if (!m_addr.empty()) {
            text += ' ';
            text += m_addr;
        }
        text += ": ";
        text += m_err ? m_err->Message() : std::string("nil");
        return text;
    }

    /// @brief 返回错误码。
    [[nodiscard]] ErrorCode Code() const noexcept override {
        // m_code 非 kUnknown 时优先：桥接层要把「原始 errno」的语义显式带出来，
        // 而不是让哨兵错误（如 ErrDeadlineExceeded，Code 为 kUnknown）吞掉它。
        if (m_code != ErrorCode::kUnknown) {
            return m_code;
        }
        return m_err ? m_err->Code() : ErrorCode::kIOError;
    }

    /// @brief 返回超时配置。
    [[nodiscard]] bool Timeout() const noexcept override {
        if (m_code != ErrorCode::kUnknown) {
            return IsTimeoutCode(m_code);
        }
        return m_err && IsTimeout(m_err);
    }
    /// @brief 返回错误是否是临时的。
    [[nodiscard]] bool Temporary() const noexcept override {
        if (m_code != ErrorCode::kUnknown) {
            return IsTemporaryCode(m_code);
        }
        return m_err && IsTemporary(m_err);
    }

    /**
     * @brief 沿底层原因递归，保持 `errors.Is` 能识别哨兵。
     * @note 基类的 `Is` 只比类型链；而 `ErrDeadlineExceeded()` 这类哨兵
     *       既不是 `NetError` 也不在 `OpError` 的祖先链上，必须显式委托。
     */
    bool Is(const Error& target) const noexcept override {
        if (Error::Is(target)) {
            return true;
        }
        return m_err && m_err->Is(target);
    }

    /// @brief 判断 Wrapping 是否成立。
    [[nodiscard]] bool IsWrapping() const noexcept override { return m_err != nullptr; }
    /// @brief 解开并返回内层错误。
    [[nodiscard]] ErrorPtr Unwrap() const override { return m_err; }

private:
    std::string m_op;
    std::string m_net;
    std::string m_addr;
    ErrorPtr m_err;
    /// 显式覆盖码：kUnknown 表示「未指定，用 m_err 的码」。
    ErrorCode m_code{ErrorCode::kUnknown};
};

// ---------------------------------------------------------------------------
// AddrError
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `*net.AddrError`：地址本身不合法（如缺少端口）。
 *
 * @details Go 1.4 的 `Timeout()` / `Temporary()` 直接 `return false`，
 *          本实现保持该语义（不是遗漏）。
 */
class AddrError final : public NetError {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.AddrError", NetError)

    /**
     * @param err [in] 失败描述（"missing port in address"）；可为空。
     * @param addr [in] 原始地址文本；可为空。
     */
    AddrError(std::string err, std::string addr)
        : m_err(std::move(err)), m_addr(std::move(addr)) {}

    /// @brief 构造失败结果。
    [[nodiscard]] const std::string& Err() const noexcept { return m_err; }
    /// @brief 返回 sockaddr 指针。
    [[nodiscard]] const std::string& Addr() const noexcept { return m_addr; }

    /// @brief 面向用户的错误文本。
    [[nodiscard]] std::string Message() const override {
        std::string text = m_err;
        if (!m_addr.empty()) {
            if (!text.empty()) {
                text += ' ';
            }
            text += m_addr;
        }
        return text;
    }

    /// @brief 返回错误码。
    [[nodiscard]] ErrorCode Code() const noexcept override {
        return ErrorCode::kInvalidArgument;
    }
    /// @brief 与 Go 1.4 一致：地址错误永远不是超时。
    [[nodiscard]] bool Timeout() const noexcept override { return false; }
    /// @brief 与 Go 1.4 一致：地址错误永远不是临时错误。
    [[nodiscard]] bool Temporary() const noexcept override { return false; }

private:
    std::string m_err;
    std::string m_addr;
};

// ---------------------------------------------------------------------------
// DNSError
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `*net.DNSError`：域名解析失败。
 *
 * @details 字段与 Go 1.4 对齐：`Err` / `Name` / `Server` / `IsTimeout`。
 *          注意 Go 1.4 的 `Temporary()` **等于** `IsTimeout`（现代 Go 改成
 *          `IsTimeout || IsTemporary`），这里保持 go14 语义。
 */
class DNSError final : public NetError {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.DNSError", NetError)

    /**
     * @param err [in] 失败描述（"no such host"/"server misbehaving"）。
     * @param name [in] 被查询的域名。
     * @param server [in] 使用的 DNS 服务器；可为空。
     * @param is_timeout [in] 是否因超时失败。
     */
    DNSError(std::string err, std::string name, std::string server,
             bool is_timeout = false)
        : m_err(std::move(err)),
          m_name(std::move(name)),
          m_server(std::move(server)),
          m_is_timeout(is_timeout) {}

    /// @brief 构造失败结果。
    [[nodiscard]] const std::string& Err() const noexcept { return m_err; }
    /// @brief 返回名称。
    [[nodiscard]] const std::string& Name() const noexcept { return m_name; }
    /// @brief 构造（不监听）。
    [[nodiscard]] const std::string& Server() const noexcept { return m_server; }
    /// @brief 判断 Timeout 是否成立。
    [[nodiscard]] bool IsTimeout() const noexcept { return m_is_timeout; }

    [[nodiscard]] std::string Message() const override {
        std::string text = "lookup " + m_name;
        if (!m_server.empty()) {
            text += " on " + m_server;
        }
        text += ": " + m_err;
        return text;
    }

    /// @brief 返回错误码。
    [[nodiscard]] ErrorCode Code() const noexcept override {
        return m_is_timeout ? ErrorCode::kTimeout : ErrorCode::kNotFound;
    }
    /// @brief 返回超时配置。
    [[nodiscard]] bool Timeout() const noexcept override { return m_is_timeout; }
    /// @brief Go 1.4 语义：`Temporary()` 等同 `IsTimeout`。
    [[nodiscard]] bool Temporary() const noexcept override { return m_is_timeout; }

private:
    std::string m_err;
    std::string m_name;
    std::string m_server;
    bool m_is_timeout{false};
};

// ---------------------------------------------------------------------------
// ParseError
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `*net.ParseError`：地址文本解析失败。
 *
 * @details 字段：`Type`（"IP address"/"MAC address"/"CIDR address"）与 `Text`。
 *          Go 1.4 只实现了 `Error()`，`Timeout()`/`Temporary()` 不存在于该类型；
 *          由于它经 `NetError` 进入统一体系，这里显式返回 false。
 */
class ParseError final : public NetError {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.ParseError", NetError)

    /**
     * @param type [in] 被解析的类别文本（"IP address"）。
     * @param text [in] 原始输入文本。
     */
    ParseError(std::string type, std::string text)
        : m_type(std::move(type)), m_text(std::move(text)) {}

    /// @brief 返回类型。
    [[nodiscard]] const std::string& Type() const noexcept { return m_type; }
    /// @brief 返回完整原文（可能很长，调用方自行决定是否输出）。
    [[nodiscard]] const std::string& Text() const noexcept { return m_text; }

    /// @brief 面向用户的错误文本。
    [[nodiscard]] std::string Message() const override {
        return "invalid " + m_type + ": " + m_text;
    }

    /// @brief 返回错误码。
    [[nodiscard]] ErrorCode Code() const noexcept override {
        return ErrorCode::kFormatError;
    }
    /// @brief 返回超时配置。
    [[nodiscard]] bool Timeout() const noexcept override { return false; }
    /// @brief 返回错误是否是临时的。
    [[nodiscard]] bool Temporary() const noexcept override { return false; }

private:
    std::string m_type;
    std::string m_text;
};

// ---------------------------------------------------------------------------
// InvalidAddrError
// ---------------------------------------------------------------------------

/**
 * @brief 对应 Go 的 `net.InvalidAddrError`（`type InvalidAddrError string`）。
 *
 * @details Go 里它是一个字符串类型，用于「地址不合法」这类最简单的情形；
 *          这里用类包装，文本即错误描述。
 */
class InvalidAddrError final : public NetError {
public:
    GO2CPP_ERROR_TYPE("go2cpp.net.InvalidAddrError", NetError)

    /// @param text [in] 错误文本。
    explicit InvalidAddrError(std::string text) : m_text(std::move(text)) {}

    /// @brief 面向用户的错误文本。
    [[nodiscard]] std::string Message() const override { return m_text; }
    /// @brief 返回错误码。
    [[nodiscard]] ErrorCode Code() const noexcept override {
        return ErrorCode::kInvalidArgument;
    }
    /// @brief 返回超时配置。
    [[nodiscard]] bool Timeout() const noexcept override { return false; }
    /// @brief 返回错误是否是临时的。
    [[nodiscard]] bool Temporary() const noexcept override { return false; }

private:
    std::string m_text;
};

// ---------------------------------------------------------------------------
// 统一判定（对应 Go 的接口断言）
// ---------------------------------------------------------------------------

/**
 * @brief 对应 `err.(net.Error).Timeout()`；非 `NetError` 退化为按 `Code()` 判定。
 *
 * @param err [in] 任意错误；空指针返回 false。
 * @return true 表示超时。
 *
 * ## 步骤
 * step1. 空指针直接 false（Go 里 nil 接口断言失败）；
 * step2. 动态类型是 `NetError` → 用它的 `Timeout()`（保留各类型的特定语义）；
 * step3. 否则用错误码判定——这样 `NewError("...", FromPosixErrno(ETIMEDOUT))`
 *        这种没走 net 类型的错误也能被正确识别。
 */
[[nodiscard]] inline bool IsTimeout(const ErrorPtr& err) noexcept {
    if (!err) {
        return false;
    }
    if (const auto* net_error = dynamic_cast<const NetError*>(err.get())) {
        return net_error->Timeout();
    }
    return IsTimeoutCode(err->Code());
}

/// @brief 对应 `err.(net.Error).Temporary()`；规则同 `IsTimeout()`。
[[nodiscard]] inline bool IsTemporary(const ErrorPtr& err) noexcept {
    if (!err) {
        return false;
    }
    if (const auto* net_error = dynamic_cast<const NetError*>(err.get())) {
        return net_error->Temporary();
    }
    return IsTemporaryCode(err->Code());
}

// ---------------------------------------------------------------------------
// 构造辅助
// ---------------------------------------------------------------------------

/**
 * @brief 把平台原生错误码转成 `ErrorCode`（POSIX errno / Winsock WSA）。
 *
 * @param code [in] 原始码：Unix 为 `errno`，Windows 为 `WSAGetLastError()`。
 * @return 对应的 `ErrorCode`；`code <= 0` 时返回 `kUnknown`（0 不是失败）。
 *
 * ## 定位
 * 跨平台错误桥的唯一入口：Linux 的 `EAGAIN(11)` 与 Windows 的
 * `WSAEWOULDBLOCK(10035)` 走不同分支，但落到的 `ErrorCode` 语义一致。
 */
constexpr ErrorCode SystemErrorCode(int code) noexcept {
    if (code <= 0) {
        return ErrorCode::kUnknown;
    }
#ifdef _WIN32
    // Winsock 段覆盖 10000–13004；小于 10000 的是 Win32 错误而非 socket 错误，
    // 由调用方改用 FromWin32Error（本文件不臆造映射）。
    if (code >= kWinSockOffset) {
        return FromWinSockError(code);
    }
    return ErrorCode::kUnknown;
#else
    return FromPosixErrno(code);
#endif
}

/**
 * @brief 构造带平台原生错误的 `OpError`。
 *
 * @param op [in] 动作名（"dial"/"read"…）。
 * @param net [in] 网络类型（"tcp"/"udp"…）；可为空。
 * @param addr [in] 地址文本；可为空。
 * @param native_code [in] 平台原生码（errno 或 WSA）。
 * @param message [in] 底层描述文本；为空时用 `"system error"`。
 * @return 非空的 `ErrorPtr`，动态类型为 `OpError`。
 *
 * @note 底层 `Err` 用 `StringError` 承载 `{message, SystemErrorCode(native_code)}`，
 *       因此既能按 `Code()` 反查原始码，又能参与 `errors.Is` / `Unwrap`。
 */
inline ErrorPtr NewOpError(std::string op, std::string net, std::string addr,
                           int native_code, std::string message = {}) {
    if (message.empty()) {
        message = "system error";
    }
    auto cause = ::go2cpp::error::NewError(std::move(message),
                                           SystemErrorCode(native_code));
    return std::make_shared<const OpError>(std::move(op), std::move(net),
                                           std::move(addr), std::move(cause),
                                           SystemErrorCode(native_code));
}

/**
 * @brief 构造 `OpError` 并把底层原因包成 `OpError`（用于非系统错误）。
 * @param op [in] 动作名。
 * @param net [in] 网络类型。
 * @param addr [in] 地址文本。
 * @param cause [in] 底层原因；可为空。
 * @return 非空 `ErrorPtr`（动态类型 `OpError`）。
 */
inline ErrorPtr NewOpError(std::string op, std::string net, std::string addr,
                           ErrorPtr cause, ErrorCode code) {
    return std::make_shared<const OpError>(std::move(op), std::move(net),
                                           std::move(addr), std::move(cause),
                                           code);
}

/**
 * @brief 构造带显式错误码的 `OpError`。
 * @param op [in] 动作名。
 * @param net [in] 网络类型。
 * @param addr [in] 地址文本。
 * @param cause [in] 底层原因；可为空。
 * @return 非空 `ErrorPtr`（动态类型 `OpError`）。
 */
inline ErrorPtr NewOpError(std::string op, std::string net, std::string addr,
                           ErrorPtr cause) {
    return std::make_shared<const OpError>(std::move(op), std::move(net),
                                           std::move(addr), std::move(cause));
}


// ---------------------------------------------------------------------------
// 旧体系适配（`go2cpp::Error`）
// ---------------------------------------------------------------------------
//
// 现状（实测）：项目里并存两套错误根接口——`go2cpp::error::Error`（新码段，
// 本文件的结构化类型都在这里）与 `go2cpp::Error`（`error/legacy.hpp`，Go
// 风格层 `go::error` 绑的是它）。`legacy.hpp` 明确写了「不能隐式互转」。
//
// `net.go.hpp` 的 `Conn`/`Listener` 返回的是旧版，所以桥接必须双向：
// 结构在**新版**里，出口是**旧版**。`LegacyNetError` 就是那个出口：文本与
// 结构与新版一致，`Is()` 额外认领旧版哨兵的文本，从而让
// `errors.Is(err, go::ErrDeadlineExceeded())` 不因桥接而失效。

/**
 * @brief 把新版结构化 net 错误适配成旧版 `go2cpp::ErrorPtr`。
 *
 * @details `Message()` 与 `Inner()` 逐字透传；`Is()` 认两类目标：
 *          一是自身（地址相等），二是 `SentinelText` 给出的旧版哨兵文本。
 *          **不按任意文本匹配**——避免把两个语义不同的错误误判为同一个。
 */
class LegacyNetError final : public ::go2cpp::Error {
public:
    LegacyNetError(go2cpp::error::ErrorPtr inner, std::string sentinel_text)
        : m_inner(std::move(inner)), m_sentinel_text(std::move(sentinel_text)) {}

    /// @brief 面向用户的错误文本。
    [[nodiscard]] std::string Message() const override {
        return m_inner ? m_inner->Message() : std::string();
    }

    /// @brief 判断两个错误是否相同（errors.Is 语义）。
    [[nodiscard]] bool Is(const ::go2cpp::Error& target) const noexcept override {
        if (::go2cpp::Error::Is(target)) {
            return true;
        }
        // 旧版哨兵（SentinelError）按「同类 + 文本相同」匹配；这里只认事先
        // 登记过的那一个文本，不会把 `dial: connection refused` 之类误认成超时。
        return !m_sentinel_text.empty() && target.Message() == m_sentinel_text;
    }

    /// @brief 取回新版结构化错误（含 `Code()` / `Op()` / `Net()` / `Addr()`）。
    [[nodiscard]] const go2cpp::error::ErrorPtr& Inner() const noexcept {
        return m_inner;
    }

private:
    go2cpp::error::ErrorPtr m_inner;
    std::string m_sentinel_text;
};

/**
 * @brief 结构化错误 → 旧版 `ErrorPtr`。
 *
 * @param inner [in] 新版错误；为空时返回空指针（成功）。
 * @param sentinel [in] 可选的旧版哨兵，其文本会被 `LegacyNetError::Is()` 认领；
 *        为空表示没有需要保留的哨兵身份。
 * @return 非空 `::go2cpp::ErrorPtr`。
 */
inline ::go2cpp::ErrorPtr ToLegacy(go2cpp::error::ErrorPtr inner,
                                   ::go2cpp::ErrorPtr sentinel = {}) {
    if (!inner) {
        return nullptr;
    }
    return std::make_shared<const LegacyNetError>(
        std::move(inner), sentinel ? sentinel->Message() : std::string());
}

/**
 * @brief 旧版 `ErrorPtr` 的超时判定（对应 `net.Error.Timeout()`）。
 * @param err [in] `go::error` 值；非 `LegacyNetError` 时返回 false（旧版没有码）。
 */
[[nodiscard]] inline bool IsTimeout(const ::go2cpp::ErrorPtr& err) noexcept {
    if (!err) {
        return false;
    }
    if (const auto* legacy = dynamic_cast<const LegacyNetError*>(err.get())) {
        return IsTimeout(legacy->Inner());
    }
    return false;
}

/// @brief 旧版 `ErrorPtr` 的临时错误判定；规则同上面的 `IsTimeout`。
[[nodiscard]] inline bool IsTemporary(const ::go2cpp::ErrorPtr& err) noexcept {
    if (!err) {
        return false;
    }
    if (const auto* legacy = dynamic_cast<const LegacyNetError*>(err.get())) {
        return IsTemporary(legacy->Inner());
    }
    return false;
}

}  // namespace go2cpp::go::net
