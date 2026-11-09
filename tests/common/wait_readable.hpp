// Copyright 2026 Go2Cpp Authors. All rights reserved.
//
// 测试通用「等句柄可读」：全仓唯一实现（#24）。
//
// 背景：tests/rd_net/test_socket.cpp 原本自带一份 poll/select 双分支实现，
// 同文件里 RecvSome 又写了一遍零超时 select 探测。两份对 EINTR、
// INVALID_HANDLE、超时取整的处理容易漂移，因此收口到这里。
//
// 语义（与 POSIX poll(POLLIN) 对齐）：
//   >0 可读（含 EOF / 连接重置，调用方继续 recv 拿具体错误）
//    0 超时
//   <0 参数错误或不可恢复的系统错误
#ifndef GO2CPP_TESTS_COMMON_WAIT_READABLE_HPP_
#define GO2CPP_TESTS_COMMON_WAIT_READABLE_HPP_

#include <cstdint>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <poll.h>
#endif

namespace go2cpp_test {

/// @brief 等一个 socket 句柄可读。
/// @param handle [in] POSIX fd 或 Windows SOCKET，统一存进 uintptr_t；
///        必须是有效句柄（无效值的行为与平台原语一致，不额外校验）。
/// @param timeout_ms [in] 超时毫秒；0 = 立即返回；负数 = 无限等待。
/// @return >0 可读；0 超时；<0 出错（EINTR/WSAEINTR 已在内部重试）。
/// @note Windows 用 select 而非 WSAPoll：测试只关心「可读」，而 WSAPoll 在
///       非阻塞 connect / UDP 上给出的 revents 与 poll 存在差异。
inline int WaitReadable(std::uintptr_t handle, int timeout_ms) {
#if defined(_WIN32)
    const SOCKET native = static_cast<SOCKET>(handle);
    for (;;) {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(native, &read_set);
        timeval timeout{};
        // 负数表示无限等待：select 的 timeval 指针传 nullptr。
        timeval* timeout_ptr = nullptr;
        if (timeout_ms >= 0) {
            timeout.tv_sec = timeout_ms / 1000;
            timeout.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);
            timeout_ptr = &timeout;
        }
        const int ready =
            ::select(0, &read_set, nullptr, nullptr, timeout_ptr);
        if (ready < 0 && ::WSAGetLastError() == WSAEINTR) {
            continue;
        }
        return ready;
    }
#else
    pollfd entry{};
    entry.fd = static_cast<int>(handle);
    entry.events = POLLIN;
    for (;;) {
        const int ready = ::poll(&entry, 1, timeout_ms);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        return ready;
    }
#endif
}

}  // namespace go2cpp_test

#endif  // GO2CPP_TESTS_COMMON_WAIT_READABLE_HPP_
