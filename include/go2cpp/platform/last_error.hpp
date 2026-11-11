/**
 * @file last_error.hpp
 * @brief 跨平台「最近一次错误」——统一 `errno` / `GetLastError` / `WSAGetLastError`。
 *
 * ## 定位
 * Linux 的错误码在 `errno`；Windows **有两套**：
 * - 系统调用：`GetLastError()`；
 * - **网络（Winsock）**：`WSAGetLastError()`。
 *
 * **混用会误判**（例如把 `WSAEWOULDBLOCK=10035` 当成 `ERROR_...`）。本模块把三条路径统一。
 *
 * ## 边界与陷阱
 * - `LastErrorCode()` **必须紧跟**失败调用之后读，中间任何函数调用都可能覆盖它；
 * - `IsWouldBlock()` 在 Linux 同时认 `EAGAIN` 和 `EWOULDBLOCK`（多数平台相等，但不保证）；
 * - `LastErrorMessage()` 返回 UTF-8（Windows 内部用 `FormatMessageW` 再转码）。
 */
#pragma once

#include <cstdint>
#include <string>

namespace go2cpp::platform {

/// @brief 读最近一次错误码（Linux `errno` / Windows `GetLastError`）。
/// @note 网络路径在 Windows 上应改用 `LastSocketErrorCode()`。
int LastErrorCode() noexcept;

/// @brief 读最近一次**网络**错误码（Linux 同 `errno`；Windows `WSAGetLastError()`）。
int LastSocketErrorCode() noexcept;

/// @brief 把错误码转成人类可读文本（UTF-8）。
std::string LastErrorMessage(int code);

/// @brief 是否是「会重试」的阻塞错误（Linux `EAGAIN/EWOULDBLOCK`；Windows `WSAEWOULDBLOCK`）。
bool IsWouldBlock(int code) noexcept;

/// @brief 是否是「被打断」（Linux `EINTR`；Windows `WSAEINTR`）。
bool IsInterrupted(int code) noexcept;

/// @brief Winsock 错误码 → errno 值（把两个错误域归一）。
/// @param wsa_code [in] `WSAGetLastError()` 的返回值；**非 Windows 平台原样返回**。
/// @return 与 POSIX 同义的 errno 值。关键映射：`WSAEWOULDBLOCK→EAGAIN`、
///         `WSAEINTR→EINTR`、`WSAEINPROGRESS→EINPROGRESS`、`WSAESHUTDOWN→EPIPE`；
///         未知码返回 `EIO`。
/// @note 为什么需要它：Windows 的 `WSAGetLastError()`（10035 等）与 `errno`
///       （EAGAIN=11）是两个域，直接比较永远不等；而 `strerror(errno)` 在
///       socket 失败后只会打印 "No error"。任何「读一次 socket 错误再按 errno
///       判据分支」的代码都必须先过这个函数。
int WsaToErrno(int wsa_code) noexcept;

/// @brief 判断错误是否表示「对端已关闭/重置连接」。
/// @param code [in] 平台错误码（Linux `errno` / Windows `WSA` 码）；Windows 也
///        接受已经 `WsaToErrno` 映射过的 errno 值（两种形态都覆盖，调用方不必
///        先判断平台）。
/// @return
/// - `true`：对端关闭/重置——Linux 为 `EPIPE`/`ECONNRESET`/`ENOTCONN`/
///   `ECONNABORTED`，Windows 另含 `WSAECONNRESET`/`WSAECONNABORTED`/
///   `WSAENOTCONN`/`WSAESHUTDOWN`。调用方**应该**清理连接，**不要**重试；
/// - `false`：其它错误（含 `EAGAIN`/`EWOULDBLOCK`/`EINTR` 这些可重试的临时
///   错误）——调用方按各自语义处理，**不要**把它当成连接已断。
/// @note Windows 没有 SIGPIPE：向已关闭连接写返回 `WSAECONNRESET`
///       （映射后可能是 `ECONNRESET` 或 `EPIPE`），所以 Windows 分支同时
///       接受 WSA 码与 errno 两种输入。
bool IsConnReset(int code) noexcept;

}  // namespace go2cpp::platform
