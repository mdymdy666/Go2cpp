/**
 * @file sigpipe.hpp
 * @brief 进程级 SIGPIPE 忽略的统一入口（tunnel / relay 等写 socket 的入口共用）。
 *
 * ## 为什么存在
 * POSIX 上向已关闭的连接写入会投递 SIGPIPE，默认动作是**终止整个进程**。
 * Socket 层已用 `MSG_NOSIGNAL` 从源头规避，但入口程序仍需要一道进程级保险
 * （例如诊断/日志路径直接调用 `write(2)`）。原先 `client_main.cpp` 与
 * `server_main.cpp` 各自复制一份 `std::signal(SIGPIPE, SIG_IGN)`，本头把平台
 * 差异收敛成一次调用。
 *
 * ## Windows
 * 没有 SIGPIPE 信号：向已关闭连接写入返回 `WSAECONNRESET` /
 * `WSAECONNABORTED`。因此本函数在 Windows 上是**空操作**，调用点无需 `#if`。
 *
 * @author go2cpp contributors
 * @date 2026-11-09
 * @copyright MIT License
 */

#pragma once

#include <csignal>

namespace go2cpp {
namespace platform {

/// @brief 忽略 SIGPIPE（幂等，可重复调用）。
///
/// @details POSIX 分支执行 `std::signal(SIGPIPE, SIG_IGN)`；Windows 分支为空。
///          `std::signal` 自 C++11 起线程安全，但仍建议在创建线程之前调用，
///          避免与尚未忽略 SIGPIPE 的写线程竞争。
///
/// @note 该函数只改**进程级**信号处置，不改变单次 `send` 的行为；需要按线程
///       屏蔽时请用 `sigprocmask`（见 `src/network/socket.cpp` 的 SendFileGuard）。
inline void IgnoreSigpipeForWrite() noexcept {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

}  // namespace platform
}  // namespace go2cpp
