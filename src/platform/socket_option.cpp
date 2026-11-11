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

bool SetReuseAddr(SocketHandle fd, int* error) {
#if defined(_WIN32)
  // Windows：SO_REUSEADDR 允许绑已占端口（危险）→ 用 SO_EXCLUSIVEADDRUSE。
  BOOL exclusive = TRUE;
  if (::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive)) != 0) {
    if (error != nullptr) *error = ::WSAGetLastError();
    return false;
  }
  // **不要**在这里设 SO_LINGER{1,0}。原因（实测，不是推测）：
  // 1. 监听 socket 上的 SO_LINGER 会被**每一条 accept 出来的连接继承**
  //    （Windows 10/11 实测 accepted 的 l_onoff==1；Linux 同样继承），于是
  //    连接正常关闭也变成 RST：发送缓冲区里未发出的数据被丢弃，对端
  //    recv 得到 ECONNRESET 而不是 EOF。HTTP/隧道/WS 的优雅关闭全部退化。
  // 2. 它对「重启绑定」也没有帮助：监听 socket 关闭本身不产生 TIME_WAIT；
  //    实测在 SO_EXCLUSIVEADDRUSE 下，即使存在服务端 TIME_WAIT 连接，
  //    同一端口也能立即重新 bind。
  // 需要「关闭时不进 TIME_WAIT」的场景，必须在连接层对**每条已连接**
  // socket 显式设 SO_LINGER{1,0}，并由业务确认 RST 丢数据的代价。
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

bool SetReuseAddr(SocketHandle fd, error::ErrorPtr* err) {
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
