/**
 * @file file_io.hpp
 * @brief 文件描述符原语的跨平台入口：定位读写 / 落盘 / close-on-exec / 等待。
 *
 * ## 为什么存在
 * `storage`（WAL、段日志）与 `relay` 直接调用 `<unistd.h>` 的
 * `pread` / `pwrite` / `fsync` / `fdatasync`，并在 `::open` 的标志里写
 * `O_CLOEXEC`。这些名字在 Windows 目标上**不存在或语义不同**：
 *
 * | 能力 | Linux | Windows（MinGW-w64 / MSVC） | 本头怎么做 |
 * |---|---|---|---|
 * | `pread` / `pwrite` | 原生（内核保证「不改文件指针、并发安全」） | CRT 没有；`_lseeki64 + _read/_write` 模拟 | 转发到 `net_types.hpp` 已实现的模拟，**不原子**（见该头的差异说明） |
 * | `fsync` / `fdatasync` | 原生 | `_commit(fd)`（对**文件 fd** 语义等价；目录项无等价物） | 转发；目录 `fsync` 仍需调用点自行 `#if` 排除 |
 * | `O_CLOEXEC` | 打开标志 | MinGW 映射到 `O_NOINHERIT`；MSVC 无 | 由 `net_types.hpp` 补齐（`#ifndef` 守卫） |
 * | `FD_CLOEXEC`（对**已打开**的 fd） | `fcntl(F_SETFD)` | `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)` | `SetCloExec` |
 * | `O_NONBLOCK`（对**文件/管道 fd**） | `fcntl(F_SETFL)` | **无等价物**：CRT 文件/管道没有非阻塞语义 | `SetNonBlocking` 在 Windows 上返回 `false` + `errno = ENOTSUP`（**能力缺口**，不是静默成功） |
 * | `poll`（对**文件 fd**） | 原生 | **无**：`WSAPoll` 只接受 socket | `WaitFd` 在 Windows 上返回 `-1` + `ENOTSUP`；调用方把它转成 `PlatformAbilityError` 并 log |
 *
 * ## 边界：不覆盖什么
 * - **不包装 `open` / `close` / `read` / `write`**：它们在两个平台的 CRT 里都有
 *   （MSVC 以 deprecated POSIX 名提供），包装只会增加一层没有语义收益的跳转；
 *   需要「Windows 上按 UTF-8 路径打开」时用 `os::File`，那是另一层职责。
 * - **不提供文件的异步/重叠 IO**：`OVERLAPPED` 版定位读写需要 `ReadFile` 的
 *   `HANDLE`，与 CRT `int fd` 的调用约定不同；本头只保证「顺序访问 + 调用方
 *   自行加锁」的场景可用（与 WAL 的装载路径一致）。
 * - **`fsync` 目录项**：Windows 不能打开目录 fd，调用点必须显式跳过。
 *
 * ## 用法
 * ```cpp
 * #include "go2cpp/platform/file_io.hpp"
 * if (go2cpp::platform::Fsync(fd) != 0) { ... }
 * const ssize_t n = go2cpp::platform::Pread(fd, buf, len, offset);
 * ```
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */

#pragma once

// net_types.hpp 已完成三件事：
// 1) POSIX 分支聚合 <unistd.h>/<fcntl.h>/<poll.h>/<sys/types.h>；
// 2) Windows 分支聚合 <io.h>/<fcntl.h>，并补齐 O_CLOEXEC、fsync、pread/pwrite；
// 3) 两个分支都提供 ssize_t / off_t / pollfd。
// 本头只在此之上加 `platform::` 命名空间，避免业务文件散写平台宏。
#include "go2cpp/platform/net_types.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>  // _set_thread_local_invalid_parameter_handler（MSVC）
#include <fcntl.h>  // POSIX: fcntl / F_GETFL / F_SETFD / FD_CLOEXEC（net_types 的 POSIX 分支不含）
#include <sys/types.h>

namespace go2cpp::platform {

/**
 * @brief 把文件 fd 的缓冲数据刷到存储设备（`fsync(2)` 的跨平台等价）。
 *
 * @param fd [in] 已打开的文件描述符；借用，不接管所有权。**不可为 socket**
 *               （Windows 上 `SOCKET` 不在 CRT fd 空间，传入必然失败）。
 * @return
 * - `0`：刷新成功（Windows 为 `_commit` 成功）；
 * - `-1`：失败，`errno` 已被设置——调用方**必须**把它当「数据可能未落盘」
 *   上报，**不要**忽略（WAL 的崩溃一致性依赖它）。
 *
 * ## 平台差异
 * - Linux：`fsync`；
 * - Windows：`_commit(fd)`（语义等价于「把 CRT 缓冲交给内核并等待落盘」，
 *   NTFS 上不保证元数据时间戳落盘）。
 */
inline int Fsync(int fd) noexcept { return ::fsync(fd); }

/**
 * @brief 只刷数据、不刷元数据（`fdatasync(2)` 的跨平台等价）。
 *
 * @param fd [in] 已打开的文件描述符；借用，不接管所有权。
 * @return `0` 成功；`-1` 失败（`errno` 已设置）。
 *
 * ## 平台差异
 * - Linux：`fdatasync`；
 * - Windows：没有独立的数据同步原语，退化为 `_commit(fd)`（可能多刷元数据，
 *   但**不会少刷数据**——对 WAL 而言是安全方向）。
 */
inline int Fdatasync(int fd) noexcept {
#if defined(_WIN32)
    return ::_commit(fd);
#else
    return ::fdatasync(fd);
#endif
}

/**
 * @brief 带偏移读，**不改变**文件位置（`pread(2)` 的跨平台等价）。
 *
 * @param fd     [in] 已打开的文件描述符；借用。
 * @param buffer [out] 接收缓冲区；调用方保证至少有 `count` 字节，不可为 nullptr
 *               （`count == 0` 时允许）。
 * @param count  [in] 最多读取的字节数；0 合法（返回 0）。
 * @param offset [in] 绝对偏移（字节）；必须 >= 0。
 * @return 读到的字节数（0 = EOF）；`-1` = 失败（`errno` 已设置）。
 *
 * ## 平台差异（重要）
 * Windows 用 `_lseeki64 + _read + 恢复位置` 模拟：**不是原子操作**，
 * 同一 fd 上的并发 `Pread`/`Pwrite` 会互踩文件指针。WAL 的装载路径是单线程
 * 顺序访问，满足该约束；多线程访问必须由调用方加锁。
 *
 * ## Windows 的 fd 有效性约束（**调用方必须保证**）
 * MSVC 的 `_lseeki64` 内部走 `_get_osfhandle`，对**已关闭/非法 fd** 会调用
 * invalid-parameter handler 并 `__fastfail`（进程以 0xC0000409 终止），**不是**
 * 返回 `-1` + `EBADF`。因此：Windows 上调用本函数前必须保证 fd 仍打开；
 * 不能把「对已关闭 fd 调用 `Pread`」当错误路径处理（Linux 可以）。同理
 * `Fsync`/`Fdatasync`（`_commit`）也要求 fd 有效。
 */
inline ssize_t Pread(int fd, void* buffer, std::size_t count,
                     off_t offset) noexcept {
    return ::pread(fd, buffer, count, offset);
}

/**
 * @brief 带偏移写，**不改变**文件位置（`pwrite(2)` 的跨平台等价）。
 *
 * @param fd     [in] 已打开的文件描述符；借用。
 * @param buffer [in] 待写数据；`count > 0` 时不可为 nullptr。
 * @param count  [in] 写入字节数；0 合法（返回 0）。
 * @param offset [in] 绝对偏移（字节）；必须 >= 0。
 * @return 实际写入的字节数；`-1` = 失败（`errno` 已设置）。
 *
 * @note 与 `Pread` 相同的 Windows 模拟限制：不原子，需调用方串行化。
 */
inline ssize_t Pwrite(int fd, const void* buffer, std::size_t count,
                      off_t offset) noexcept {
    return ::pwrite(fd, buffer, count, offset);
}

/**
 * @brief 对**已打开**的文件 fd 设置 close-on-exec。
 *
 * @param fd [in] 文件描述符；借用，`fd < 0` 时返回 `false`。
 * @return
 * - `true`：已设置（或平台保证不可继承）；
 * - `false`：设置失败，`errno` 已设置（Windows 为 `EBADF`/`EINVAL`）。
 *
 * ## 平台差异
 * - Linux：`fcntl(F_SETFD, FD_CLOEXEC)`；
 * - Windows：`_get_osfhandle` 取 `HANDLE` 后
 *   `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`。CRT 句柄默认不可继承，
 *   这里仍显式清一次，防止调用方在 `open` 时用了可继承标志。
 *
 * @note socket 不走本函数：Windows 的 `SOCKET` 不是 CRT fd，请用
 *       `socket_compat.hpp` 的 `SetCloExec(SocketHandle)`。
 */
inline bool SetCloExec(int fd) noexcept {
#if defined(_WIN32)
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    // _get_osfhandle 对非法 fd 会调用 CRT invalid parameter handler；默认实现
    // 在 Release 下直接终止进程（fastfail）。「检查一个无效 fd」不应杀进程：
    // 用线程局部 handler 临时吞掉，不污染全局状态（P2-13：SetCloExec fastfail）。
    const _invalid_parameter_handler previous =
        ::_set_thread_local_invalid_parameter_handler(
            [](const wchar_t*, const wchar_t*, const wchar_t*, unsigned int,
               uintptr_t) noexcept {});
    const HANDLE handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
    (void)::_set_thread_local_invalid_parameter_handler(previous);
    if (handle == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return false;
    }
    if (::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0) == 0) {
        errno = EINVAL;
        return false;
    }
    return true;
#else
    return ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
#endif
}

/**
 * @brief 把**文件/管道** fd 设为非阻塞。
 *
 * @param fd [in] 文件描述符；借用。
 * @return
 * - `true`：已设为非阻塞；
 * - `false`：失败。Linux 下 `errno` 为 `fcntl` 的错误；**Windows 下固定为
 *   `ENOTSUP`**——这是真实能力缺口，不是参数错误。
 *
 * ## Windows 能力缺口
 * CRT 的文件/管道句柄没有「非阻塞」语义（`PIPE_NOWAIT` 已被官方标记为
 * 遗留且行为不可靠）。需要「不阻塞」的等待时，调用方必须改用
 * `WaitFd`（Windows 同样不支持文件 fd）或工作线程 + 重叠 IO。
 * **本函数不会假装成功**：返回 `false` 且 `errno = ENOTSUP`，调用方应把它
 * 转成 `PlatformAbilityError("file_nonblock", ...)` 并 log。
 */
inline bool SetNonBlocking(int fd) noexcept {
#if defined(_WIN32)
    (void)fd;
    errno = ENOTSUP;
    return false;
#else
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

/**
 * @brief 把文件截断到指定长度（`truncate(2)` 的跨平台入口）。
 *
 * @param path [in] UTF-8 路径；借用，函数返回后不再引用。不可为 nullptr。
 * @param size [in] 目标长度（字节）；必须 >= 0。超过当前长度时按平台语义补零。
 * @return
 * - `0`：截断完成——调用方可以按新长度继续追加；
 * - `-1`：失败，`errno` 已设置（路径不存在、权限不足、Windows 文件被独占打开）。
 *
 * ## 平台差异
 * - Linux：`truncate(path, size)`（只改元数据，非原子）；
 * - Windows：`_open` + `_chsize_s`。若文件正被其它句柄以不共享的方式打开，
 *   会失败（`ERROR_SHARING_VIOLATION`，映射为 `EACCES`）。
 *
 * @note 非原子：截断与随后的写入之间崩溃可能留下「已截断但未写」的段尾。
 *       段日志的调用点只截断最后一段的尾部垃圾，失败即中止装载，可接受。
 */
inline int Truncate(const char* path, std::int64_t size) noexcept {
#if defined(_WIN32)
    if (path == nullptr || size < 0) {
        errno = EINVAL;
        return -1;
    }
    const int fd = ::_open(path, _O_RDWR | _O_BINARY);
    if (fd < 0) {
        return -1;
    }
    const errno_t rc = ::_chsize_s(fd, size);
    const int saved = errno;
    (void)::_close(fd);
    if (rc != 0) {
      // `_chsize_s` 用**返回值**报告错误、**不设置 errno**（MSVC 文档）；
      // 而本函数的契约是「失败时 errno 已设置」。不把返回码写回 errno，
      // 调用方会看到 -1 + errno=0（上一个无关错误的值），既无法定位原因，
      // 也与 Linux `truncate(2)` 的错误域不一致。errno_t 与 errno 数值同域。
      errno = static_cast<int>(rc);
      return -1;
    }
    errno = saved;
    return 0;
#else
    if (path == nullptr || size < 0) {
        errno = EINVAL;
        return -1;
    }
    return ::truncate(path, static_cast<off_t>(size));
#endif
}

/**
 * @brief 等待**文件/管道** fd 就绪（`poll(2)` 的跨平台入口）。
 *
 * @param fd         [in] 文件描述符；借用。
 * @param events     [in] `POLLIN` / `POLLOUT`（可位或）。
 * @param timeout_ms [in] 超时毫秒；0 立即返回，负数无限等待。
 * @return >0 = 就绪个数；0 = 超时；`-1` = 失败或**平台不支持**。
 *
 * ## Windows 能力缺口（本头的核心边界）
 * `WSAPoll` 只接受 `SOCKET`，不能监听普通文件/管道/`HANDLE`。因此本函数在
 * Windows 上恒返回 `-1` 且 `errno = ENOTSUP`；调用方**必须**把它视为能力缺失
 * （转 `PlatformAbilityError("file_poll", ...)` 并 log），**不得**当成超时或
 * 可读继续往下走。socket 请用 `socket_compat.hpp` 的 `WaitSocket`。
 */
inline int WaitFd(int fd, short events, int timeout_ms) noexcept {
#if defined(_WIN32)
    (void)fd;
    (void)events;
    (void)timeout_ms;
    errno = ENOTSUP;
    return -1;
#else
    // 负 fd 不是「等不到事件」：poll(2) 会以 revents=POLLNVAL 立即返回 1，
    // 调用方看到 >0 当成「就绪」继续 read/write，失败被推迟到下一次 IO 且
    // 原因丢失。与 Windows 分支一致按 EBADF 失败（P2-13）。
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    pollfd entry{};
    entry.fd = fd;
    entry.events = events;
    entry.revents = 0;
    const int ready = ::poll(&entry, 1, timeout_ms);
    if (ready > 0 && (entry.revents & POLLNVAL) != 0) {
        errno = EBADF;
        return -1;
    }
    return ready;
#endif
}

}  // namespace go2cpp::platform
