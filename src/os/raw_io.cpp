// ===========================================================================
// Windows 实现：裸系统调用封装（全符号 + 显式失败）
// ===========================================================================
//
// ## 为什么 Windows 上不支持
//
// 这一层的**全部价值**是「绕过 hook 与 libc，直接发 `syscall` 指令」。Windows
// 没有等价入口：
//
// | 封装 | POSIX | Windows 现状 |
// |---|---|---|
// | `RawRead`/`RawWrite`/`RawClose` | `SYS_read/write/close` | 只有 CRT `_read/_write/_close`（会过 CRT 锁，不是裸调用） |
// | `RawPoll`/`RawPpoll` | `SYS_poll/ppoll` | `WSAPoll` 只接受 **socket**，不能等管道/文件/事件 |
// | `RawFcntl` | `SYS_fcntl` | 无 `fcntl`；`SetHandleInformation`/`_setmode` 语义不同 |
// | `RawDup`/`RawDup2`/`RawDup3` | `SYS_dup*` | `_dup/_dup2` 只对 CRT fd 有效，且无 `dup3` 的原子 `O_CLOEXEC` |
// | `RawPipe2` | `SYS_pipe2` | `CreatePipe` 产出 HANDLE，不是 POSIX fd |
// | `RawSocketPair` | `SYS_socketpair(AF_UNIX)` | 无 `socketpair`；`AF_UNIX` 在 Win10+ 才有且不支持 `SOCK_SEQPACKET` |
// | `RawCloseRange` | `SYS_close_range` | 无「批量关闭区间」 |
// | `RawNanosleep` | `SYS_nanosleep` | `Sleep`/`WaitableTimer`，与「纳秒精度」不对齐 |
// | `SetNonBlocking`/`SetBlocking` | `fcntl(O_NONBLOCK)` | 管道/文件无 `O_NONBLOCK` 概念 |
// | `SetCloseOnExec` | `fcntl(FD_CLOEXEC)` | 句柄继承位（`HANDLE_FLAG_INHERIT`）是另一套语义 |
//
// 关键点：**这些函数在 Windows 上没有任何调用者**——`file`/`dir`/`channel`/`proc`
// 的 Windows 分支都走显式失败实现，不经过这一层。本文件存在的唯一原因是
// 「全符号可链接」：将来有人写 Windows 适配时，应该拿到一个**可断言的**
// `-1 + ENOSYS`，而不是 LNK2019。
//
// ## 调用方应该怎么做
//
// 1. **不要**在 Windows 上调用本层的任何函数。需要 fd 语义请直接用 Win32：
//    `ReadFile`/`WriteFile`/`CloseHandle`，等待用 `WaitForSingleObject`/IOCP。
// 2. 需要一个「跨平台的 fd 抽象」时，按平台分支写两份实现，不要试图让本层
//    在 Windows 上「凑合工作」——那会得到「读得到但 poll 不了」的半成品。
// 3. 若只是需要「把 errno 变成返回值」，Windows 侧应使用 `GetLastError()`；
//    本层不改写 `errno` 之外的任何全局状态。
//
// ## 失败语义（可断言）
//
// - 返回 `ssize_t`/`int` 的函数：`-1`，且 `errno == ENOSYS`；
// - 返回 `bool` 的 `Set*`：`false`，且 `errno == ENOSYS`；
// - 不写输出参数、不分配内存、不改变任何句柄状态。
#if defined(_WIN32)

#include "raw_io.hpp"

#include <cerrno>

namespace go2cpp::os::detail {

namespace {

/// 统一的「该平台没有此能力」返回：`-1` + `ENOSYS`。
int Fail() noexcept {
    errno = ENOSYS;
    return -1;
}

/// `Set*` 版本：`false` + `ENOSYS`。
bool FailBool() noexcept {
    errno = ENOSYS;
    return false;
}

}  // namespace

ssize_t RawRead(int /*fd*/, void* /*buffer*/, std::size_t /*count*/) noexcept {
    return static_cast<ssize_t>(Fail());
}

ssize_t RawWrite(int /*fd*/, const void* /*buffer*/, std::size_t /*count*/) noexcept {
    return static_cast<ssize_t>(Fail());
}

int RawClose(int /*fd*/) noexcept { return Fail(); }

int RawPoll(pollfd* /*descriptors*/, nfds_t /*count*/, int /*timeout_ms*/) noexcept {
    return Fail();
}

int RawPpoll(pollfd* /*descriptors*/, nfds_t /*count*/, const timespec* /*timeout*/,
             const void* /*sigmask*/) noexcept {
    return Fail();
}

int RawFcntl(int /*fd*/, int /*command*/, long /*argument*/) noexcept { return Fail(); }

int RawDup(int /*fd*/) noexcept { return Fail(); }

int RawDup2(int /*old_fd*/, int /*new_fd*/) noexcept { return Fail(); }

int RawDup3(int /*old_fd*/, int /*new_fd*/, int /*flags*/) noexcept { return Fail(); }

int RawPipe2(int /*fds*/[2], int /*flags*/) noexcept { return Fail(); }

int RawSocketPair(int /*address_family*/, int /*type*/, int /*protocol*/,
                  int /*fds*/[2]) noexcept {
    return Fail();
}

int RawCloseRange(unsigned int /*first*/, unsigned int /*last*/,
                  unsigned int /*flags*/) noexcept {
    return Fail();
}

int RawNanosleep(long /*seconds*/, long /*nanoseconds*/) noexcept { return Fail(); }

bool SetNonBlocking(int /*fd*/) noexcept { return FailBool(); }

bool SetBlocking(int /*fd*/) noexcept { return FailBool(); }

bool SetCloseOnExec(int /*fd*/, bool /*enabled*/) noexcept { return FailBool(); }

}  // namespace go2cpp::os::detail

#else

/**
 * @file raw_io.cpp
 * @brief 裸系统调用封装的实现。
 *
 * 这些函数只做「syscall + 错误返回」，不含重试/超时逻辑（由调用点统一处理），
 * 也不分配内存（`fork` 之后的子进程可以安全调用）。
 */
#include "raw_io.hpp"

#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace go2cpp::os::detail {

ssize_t RawRead(int fd, void* buffer, std::size_t count) noexcept {
    return static_cast<ssize_t>(::syscall(SYS_read, fd, buffer, count));
}

ssize_t RawWrite(int fd, const void* buffer, std::size_t count) noexcept {
    return static_cast<ssize_t>(::syscall(SYS_write, fd, buffer, count));
}

int RawClose(int fd) noexcept {
    return static_cast<int>(::syscall(SYS_close, fd));
}

int RawPoll(struct pollfd* descriptors, nfds_t count, int timeout_ms) noexcept {
    return static_cast<int>(::syscall(SYS_poll, descriptors, count, timeout_ms));
}

int RawPpoll(struct pollfd* descriptors, nfds_t count, const struct timespec* timeout,
             const void* sigmask) noexcept {
    return static_cast<int>(
        ::syscall(SYS_ppoll, descriptors, count, timeout, sigmask, sizeof(sigset_t)));
}

int RawFcntl(int fd, int command, long argument) noexcept {
    return static_cast<int>(::syscall(SYS_fcntl, fd, command, argument));
}

int RawDup(int fd) noexcept {
    return static_cast<int>(::syscall(SYS_dup, fd));
}

int RawDup2(int old_fd, int new_fd) noexcept {
    return static_cast<int>(::syscall(SYS_dup2, old_fd, new_fd));
}

int RawDup3(int old_fd, int new_fd, int flags) noexcept {
#ifdef SYS_dup3
    return static_cast<int>(::syscall(SYS_dup3, old_fd, new_fd, flags));
#else
    (void)old_fd;
    (void)new_fd;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

int RawPipe2(int fds[2], int flags) noexcept {
#ifdef SYS_pipe2
    return static_cast<int>(::syscall(SYS_pipe2, fds, flags));
#else
    (void)fds;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

int RawSocketPair(int address_family, int type, int protocol, int fds[2]) noexcept {
    return static_cast<int>(
        ::syscall(SYS_socketpair, address_family, type, protocol, fds));
}

int RawCloseRange(unsigned int first, unsigned int last, unsigned int flags) noexcept {
#ifdef SYS_close_range
    return static_cast<int>(::syscall(SYS_close_range, first, last, flags));
#else
    (void)first;
    (void)last;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

int RawNanosleep(long seconds, long nanoseconds) noexcept {
    struct timespec request {};
    request.tv_sec = static_cast<time_t>(seconds);
    request.tv_nsec = nanoseconds;
    return static_cast<int>(::syscall(SYS_nanosleep, &request, nullptr));
}

bool SetNonBlocking(int fd) noexcept {
    const int flags = RawFcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    if ((flags & O_NONBLOCK) != 0) {
        return true;
    }
    return RawFcntl(fd, F_SETFL, static_cast<long>(flags | O_NONBLOCK)) == 0;
}

bool SetBlocking(int fd) noexcept {
    const int flags = RawFcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    if ((flags & O_NONBLOCK) == 0) {
        return true;
    }
    return RawFcntl(fd, F_SETFL, static_cast<long>(flags & ~O_NONBLOCK)) == 0;
}

bool SetCloseOnExec(int fd, bool enabled) noexcept {
    const int flags = RawFcntl(fd, F_GETFD, 0);
    if (flags < 0) {
        return false;
    }
    const int next = enabled ? (flags | FD_CLOEXEC) : (flags & ~FD_CLOEXEC);
    return RawFcntl(fd, F_SETFD, static_cast<long>(next)) == 0;
}

}  // namespace go2cpp::os::detail

#endif  // defined(_WIN32)
