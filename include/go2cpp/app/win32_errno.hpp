/**
 * @file win32_errno.hpp
 * @brief Win32 文件 IO 错误码 -> POSIX `errno` 的映射。
 *
 * ## 为什么存在
 * `ReadFile` / `WriteFile` 失败时只写 `GetLastError()`，而 `resource.cpp` 的
 * 定位读写包装按 POSIX 约定返回 `-1` 并设置 `errno`。原先统一写 `EIO`，把
 * 「权限不足 / 磁盘满 / 句柄无效 / 文件不存在」压成同一个值，排障时无法区分。
 * 本头把常见 Win32 错误码映射成对应的 errno 值，调用点只写
 * `errno = Win32ErrorToErrno(GetLastError())`。
 *
 * ## 范围
 * 只服务于 `src/app/resource.cpp` 的 `PreadCompat` / `PwriteCompat`。非 Windows
 * 平台不提供该函数（POSIX 系统调用本身就会设置正确的 errno）。
 *
 * @author go2cpp contributors
 * @date 2026-11-09
 * @copyright MIT License
 */

#pragma once

#if defined(_WIN32)

// 与 net_types.hpp 保持一致：裁掉 MFC/OLE，禁掉 min/max 宏，
// 避免本头被单独包含时污染后续 <algorithm> 等标准头。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cerrno>

namespace go2cpp {
namespace app {

/// @brief 把 `GetLastError()` 的 DWORD 错误码映射成 POSIX errno。
///
/// @param win32_error [in] `GetLastError()` 的返回值（`DWORD` / `unsigned long`）；
///        0 表示成功，按未知错误处理返回 `EIO`。
/// @return 对应的 errno 值——调用方**必须**在返回 -1 前把它赋给 `errno`；
///         映射不到的码回落 `EIO`（保留「IO 失败」语义，但不再吞掉可识别的类别）。
///
/// ## 定位
/// 文件定位读写的唯一错误翻译点。错了会让上层把「无权限」误判成「磁盘故障」，
/// 排障方向直接跑偏。
///
/// ## 并发/失败语义
/// - 纯函数，无状态；任意线程可调用；
/// - 不修改 `errno`，调用方负责赋值；
/// - 不调用 `GetLastError()`（避免覆盖调用方刚取的错误码），错误码由参数传入。
inline int Win32ErrorToErrno(unsigned long win32_error) noexcept {
    switch (win32_error) {
        // 文件/路径不存在、驱动器无效、网络路径不可达。
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_DRIVE:
        case ERROR_BAD_NETPATH:
        case ERROR_BAD_NET_NAME:
            return ENOENT;
        // 权限/共享冲突：与 POSIX EACCES 的「不允许访问」语义对齐。
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
            return EACCES;
        // 句柄无效（含已关闭的 fd）。
        case ERROR_INVALID_HANDLE:
            return EBADF;
        // 磁盘满。
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return ENOSPC;
        // 内存不足。
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
            return ENOMEM;
        // 只读介质。
        case ERROR_WRITE_PROTECT:
            return EROFS;
        // 路径中某段不是目录。
        case ERROR_DIRECTORY:
            return ENOTDIR;
        // 已存在。
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:
            return EEXIST;
        // 管道断开：对端已关闭。
        case ERROR_BROKEN_PIPE:
        case ERROR_NO_DATA:
            return EPIPE;
        // 操作被取消（可重试）。
        case ERROR_OPERATION_ABORTED:
            return EINTR;
        // 跨设备。
        case ERROR_NOT_SAME_DEVICE:
            return EXDEV;
        // 文件名/路径过长。
        case ERROR_FILENAME_EXCED_RANGE:
            return ENAMETOOLONG;
        // 打开文件过多。
        case ERROR_TOO_MANY_OPEN_FILES:
            return EMFILE;
        // 参数非法。
        case ERROR_INVALID_PARAMETER:
            return EINVAL;
        default:
            return EIO;
    }
}

}  // namespace app
}  // namespace go2cpp

#endif  // _WIN32
