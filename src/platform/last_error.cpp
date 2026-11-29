/**
 * @file last_error.cpp
 * @brief 跨平台错误码实现（Linux errno / Windows GetLastError / WSAGetLastError）。
 */
#include "go2cpp/platform/last_error.hpp"

#if defined(_WIN32)
// winsock2.h 必须先于 windows.h：否则 windows.h 会先拉入旧 winsock.h，
// 之后 winsock2.h 触发重定义/警告（MinGW 实测 "Please include winsock2.h
// before windows.h"）。
#include <winsock2.h>  // WSAGetLastError
#include <windows.h>

#include <cerrno>  // EPIPE/ECONNRESET/...：IsConnReset 的 errno 形态判据
#else
#include <cerrno>
#include <cstring>
#endif

namespace go2cpp::platform {

int LastErrorCode() noexcept {
#if defined(_WIN32)
  return static_cast<int>(::GetLastError());
#else
  return errno;
#endif
}

int LastSocketErrorCode() noexcept {
#if defined(_WIN32)
  return ::WSAGetLastError();
#else
  return errno;
#endif
}

std::string LastErrorMessage(int code) {
#if defined(_WIN32)
  // 系统错误：FormatMessageW → UTF-8
  wchar_t* buf = nullptr;
  const DWORD len = ::FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
  std::string out;
  if (len > 0 && buf != nullptr) {
    // 宽字符 → UTF-8（简单转换，够用）
    const int need = ::WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len),
                                           nullptr, 0, nullptr, nullptr);
    if (need > 0) {
      out.resize(static_cast<std::size_t>(need));
      ::WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), out.data(),
                            need, nullptr, nullptr);
    }
    ::LocalFree(buf);
  }
  // FormatMessageW 返回的文本自带尾部换行（例如「拒绝访问。\r\n」），不裁剪
  // 会让每条错误日志后面多出一个空行。libuv 的 src/win/error.c 同样在这里
  // 去掉尾部 CR/LF；这里对 UTF-8 结果裁剪（CR/LF 是 ASCII，不受转码影响）。
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
    out.pop_back();
  }
  if (out.empty()) {
    out = "error " + std::to_string(code);
  }
  return out;
#else
  return std::string(::strerror(code));
#endif
}

int WsaToErrno(int wsa_code) noexcept {
#if defined(_WIN32)
  switch (wsa_code) {
    case 0:
      return 0;
    case WSAEWOULDBLOCK:
      return EAGAIN;
    case WSAEINTR:
      return EINTR;
    // Winsock 的非阻塞 connect 可能报 WSAEINPROGRESS/WSAEALREADY；
    // POSIX 的同义错误是 EINPROGRESS/EALREADY，映射后上层才能按同一判据处理。
    case WSAEINPROGRESS:
      return EINPROGRESS;
    case WSAEALREADY:
      return EALREADY;
    case WSAECONNRESET:
      return ECONNRESET;
    case WSAECONNABORTED:
      return ECONNABORTED;
    case WSAECONNREFUSED:
      return ECONNREFUSED;
    case WSAETIMEDOUT:
      return ETIMEDOUT;
    case WSAENOTSOCK:
      return EBADF;
    case WSAEBADF:
      return EBADF;
    case WSAEINVAL:
      return EINVAL;
    case WSAEMSGSIZE:
      return EMSGSIZE;
    case WSAEAFNOSUPPORT:
      return EAFNOSUPPORT;
    case WSAENOBUFS:
      return ENOBUFS;
    case WSAEADDRINUSE:
      return EADDRINUSE;
    case WSAEADDRNOTAVAIL:
      return EADDRNOTAVAIL;
    // 本轮补的 3 个高频码：此前全部落 default:EIO，日志无法区分
    // 「网络断开」「协议族不支持」「Winsock 未初始化」。
    // WSAENOTINITIALISED 在 POSIX 没有对应 errno，显式归 EIO（原始码 10093
    // 仍在 WSAGetLastError 里可读）；另外两个用 POSIX 同义码。
    case WSAENETDOWN:
      return ENETDOWN;
    case WSAEPROTONOSUPPORT:
      return EPROTONOSUPPORT;
    case WSAENOTINITIALISED:
      return EIO;
    case WSAENETUNREACH:
      return ENETUNREACH;
    case WSAEHOSTUNREACH:
      return EHOSTUNREACH;
    case WSAEACCES:
      return EACCES;
    case WSAEOPNOTSUPP:
      return EOPNOTSUPP;
    case WSAENOTCONN:
      return ENOTCONN;
    case WSAESHUTDOWN:
      return EPIPE;
    case WSAEFAULT:
      return EFAULT;
    case WSAEMFILE:
      return EMFILE;
    default:
      return EIO;
  }
#else
  return wsa_code;
#endif
}

bool IsWouldBlock(int code) noexcept {
#if defined(_WIN32)
  return code == WSAEWOULDBLOCK;
#else
  return code == EAGAIN || code == EWOULDBLOCK;
#endif
}

bool IsInterrupted(int code) noexcept {
#if defined(_WIN32)
  return code == WSAEINTR;
#else
  return code == EINTR;
#endif
}

bool IsConnReset(int code) noexcept {
#if defined(_WIN32)
  // 归一 WSA 码：Windows 的连接关闭/重置有四个来源——
  // WSAECONNRESET（RST）、WSAECONNABORTED（本端中止）、WSAENOTCONN（未连接）、
  // WSAESHUTDOWN（对端已 shutdown，写它等于 POSIX 的 EPIPE）。
  switch (code) {
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAENOTCONN:
    case WSAESHUTDOWN:
      return true;
    default:
      break;
  }
  // 调用方也可能传已经映射过的 errno（network 层 WsaToErrno 的输出），
  // 因此再按 Linux 的同一组 errno 判断，保证两平台判据一致。
  return code == EPIPE || code == ECONNRESET || code == ENOTCONN ||
         code == ECONNABORTED;
#else
  // EPIPE：写已关闭连接（本端收到对端 FIN 后继续写）；
  // ECONNRESET：对端 RST；
  // ENOTCONN / ECONNABORTED：连接已不可用（未连接 / 本端被中止）。
  // EAGAIN/EWOULDBLOCK/EINTR 不在此列：它们是可重试的临时错误。
  return code == EPIPE || code == ECONNRESET || code == ENOTCONN ||
         code == ECONNABORTED;
#endif
}

}  // namespace go2cpp::platform
