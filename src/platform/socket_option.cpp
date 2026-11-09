/**
 * @file socket_option.cpp
 * @brief `socket_option.hpp` 的平台实现。
 */
#include "go2cpp/platform/socket_option.hpp"

#include "error_support.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <cerrno>
#endif

namespace go2cpp::platform {

bool SetReuseAddr(int fd, int* error) {
#if defined(_WIN32)
  // Windows：SO_REUSEADDR 允许绑已占端口（危险）→ 用 SO_EXCLUSIVEADDRUSE。
  BOOL exclusive = TRUE;
  if (::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive)) != 0) {
    if (error != nullptr) *error = ::WSAGetLastError();
    return false;
  }
  // SO_LINGER{1,0}：close 时发 RST，跳过 TIME_WAIT（否则重启会 WSAEADDRINUSE）。
  struct linger lg {};
  lg.l_onoff = 1;
  lg.l_linger = 0;
  if (::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_LINGER,
                   reinterpret_cast<const char*>(&lg), sizeof(lg)) != 0) {
    if (error != nullptr) *error = ::WSAGetLastError();
    return false;
  }
  return true;
#else
  int enable = 1;
  if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) != 0) {
    if (error != nullptr) *error = errno;
    return false;
  }
  return true;
#endif
}

bool SetReuseAddr(int fd, error::ErrorPtr* err) {
  int code = 0;
  // step1: 平台逻辑只有一份：复用旧 int* 形态（两平台选项差异都在那里）。
  if (SetReuseAddr(fd, &code)) {
    // step2: 成功时清空出口，释放调用方可能持有的旧错误。
    if (err != nullptr) {
      err->reset();
    }
    return true;
  }
  // step3: 宽松语义：err == nullptr 时**不构造**错误对象，只返回 false。
  if (err != nullptr) {
    *err = detail::MakeSystemError("SetReuseAddr", code,
                                   "fd=" + std::to_string(fd));
  }
  return false;
}

}  // namespace go2cpp::platform
