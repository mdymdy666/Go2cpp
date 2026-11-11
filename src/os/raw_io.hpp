/**
 * @file raw_io.hpp
 * @brief `os` 进程/通道子层的**裸系统调用**内部封装（不对外安装）。
 *
 * ## 为什么需要这一层
 *
 * `go2cpp_hook` 会拦截 `read`/`write`/`close`/`poll`/`fcntl`/`dup` 等 libc
 * 符号，并在 Fiber 中 park 当前 Fiber。`os` 的定位是「阻塞调用不放进 Fiber」，
 * 因此本模块内部**一律**走 `::syscall(SYS_*)`：
 *
 * - 等价于 hook 提供的 `read_f`/`write_f`/`close_f`/`poll_f`，但**不依赖**
 *   `go2cpp_hook` 共享库，Hook-off 构建同样可用（`src/os/file.cpp` 是同一先例）；
 * - `fork` 之后只能调用 async-signal-safe 函数，裸 syscall 不会碰 libc 锁。
 *
 * ## 边界
 *
 * - 只做「把 errno 变成可判断的返回值」这一件事，不分配内存、不打日志；
 * - `Poll` 在 `EINTR` 时返回 -1 并保留 errno，由调用方决定是否重试（本模块
 *   统一在调用点重试，避免把 EINTR 泄漏给上层）；
 * - 所有函数都在 `go2cpp::os::detail` 下，属于实现细节，不承诺 ABI。
 *
 * ## Windows（重要）
 *
 * Windows 没有 `syscall(SYS_*)` 入口，也没有 POSIX fd 上的 `poll`。本头在
 * Windows 上仍然**可 include、可链接**，但每个函数都返回 `-1`（`Set*` 返回
 * `false`）并置 `errno = ENOSYS`：它们在 Windows 上**没有任何调用者**（各模块的
 * Windows 分支不走这一层），完整的显式失败实现只为满足「全符号可链接」的约定，
 * 避免将来有人写 Windows 适配时拿到 LNK2019 而不是明确错误。
 * 调用方**不要**在 Windows 上调用这些函数；需要 fd 语义请直接用 Win32 API。
 *
 * 类型来自 `include/go2cpp/platform/net_types.hpp`（全局命名空间补齐
 * `ssize_t`/`pollfd`/`nfds_t`），因此本头在两个平台上都可以被包含。
 */
#pragma once

#include <cstddef>
#include <time.h>  // struct timespec（ppoll 的超时参数；两个平台都需要）

#if defined(_WIN32)
// Windows 没有 <poll.h> / POSIX <sys/types.h>：项目平台层提供 ssize_t 与
// pollfd/nfds_t 的等价声明（pollfd = WSAPOLLFD，仅用于**传参兼容**；本层在
// Windows 上不会真的 poll，见上面的「Windows」一节）。
#include "go2cpp/platform/net_types.hpp"
#else
#include <poll.h>
#include <sys/types.h>
#endif

namespace go2cpp::os::detail {

/// `SYS_read` 裸调用；返回 -1 时 `errno` 有效。
ssize_t RawRead(int fd, void* buffer, std::size_t count) noexcept;

/// `SYS_write` 裸调用。
ssize_t RawWrite(int fd, const void* buffer, std::size_t count) noexcept;

/// `SYS_close` 裸调用；不触发 hook 的 close 通知（进程 fd 不归 FdManager 管）。
int RawClose(int fd) noexcept;

/// `SYS_poll` 裸调用。
int RawPoll(pollfd* descriptors, nfds_t count, int timeout_ms) noexcept;

/// `SYS_ppoll` 裸调用；`sigmask` 传 nullptr 表示不修改信号掩码。
int RawPpoll(pollfd* descriptors, nfds_t count, const timespec* timeout,
             const void* sigmask) noexcept;

/// `SYS_fcntl` 裸调用（可变参数按 long 传递）。
int RawFcntl(int fd, int command, long argument) noexcept;

/// `SYS_dup` 裸调用。
int RawDup(int fd) noexcept;

/// `SYS_dup2` 裸调用。
int RawDup2(int old_fd, int new_fd) noexcept;

/// `SYS_dup3` 裸调用（支持 O_CLOEXEC）。
int RawDup3(int old_fd, int new_fd, int flags) noexcept;

/// `SYS_pipe2` 裸调用。
int RawPipe2(int fds[2], int flags) noexcept;

/// `SYS_socketpair` 裸调用；`address_family`/`type`/`protocol` 与 `socketpair(2)` 一致。
int RawSocketPair(int address_family, int type, int protocol, int fds[2]) noexcept;

/// `SYS_close_range` 裸调用；返回 -1 且 errno == ENOSYS 表示内核不支持。
int RawCloseRange(unsigned int first, unsigned int last, unsigned int flags) noexcept;

/// `SYS_nanosleep` 裸调用（用于超时轮询）。
int RawNanosleep(long seconds, long nanoseconds) noexcept;

/** @brief 把 fd 设为非阻塞（保留其他标志位）。 */
bool SetNonBlocking(int fd) noexcept;

/** @brief 把 fd 设为阻塞。 */
bool SetBlocking(int fd) noexcept;

/** @brief 设置或清除 `FD_CLOEXEC`。 */
bool SetCloseOnExec(int fd, bool enabled) noexcept;

}  // namespace go2cpp::os::detail
