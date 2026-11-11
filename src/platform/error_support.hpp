/**
 * @file error_support.hpp
 * @brief `platform` 模块**内部**：把系统错误码归一成 `go2cpp::error` 错误对象。
 *
 * ## 定位
 * `platform` 的旧形态只回传 `int* error`（errno / `GetLastError` / WSA 码），
 * 调用方拿到一个**平台相关**的裸数字，无法程序化判断「是权限、还是不存在」。
 * 本头是 `platform` 内**唯一**的转换点：
 *
 * - `MapSystemErrorCode()`：系统错误码 → 公共 `ErrorCode`（平台差异只在这里）；
 * - `MakeSystemError()`：构造带操作名、上下文与系统文本的错误对象。
 *
 * ## 为什么放在 `src/` 而不是 `include/`
 * 映射表是**实现细节**：调用方只应依赖公共 `ErrorCode` 的语义，不应依赖
 * 「Linux `ENOTDIR` 映射成哪个码」这种会随平台调整的事实。公开头只暴露
 * `ErrorPtr`，映射规则留在实现侧，避免成为 ABI/行为契约。
 *
 * ## 失败语义
 * 未知码一律退化为 `kIOError`（数据面失败），不猜测；`kPlatformUnsupported`
 * 走 `PlatformAbilityError`（该平台根本没有这个机制），与普通 IO 失败区分。
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */
#pragma once

#include "go2cpp/error/error.hpp"
#include "go2cpp/platform/last_error.hpp"

#include <cerrno>
#include <string>
#include <string_view>

namespace go2cpp::platform {
namespace detail {

/**
 * @brief 系统错误码 → 公共错误码。
 *
 * @param code [in] 平台错误码：Linux `errno`；Windows 为 `GetLastError()` 或
 *             `WSAGetLastError()` 的返回值（WSA 码 >= 10000，与 Win32 码不重叠）。
 * @return 内置 `ErrorCode`；未知码返回 `kIOError`。
 *
 * @note **只做分类，不改写错误码**：调用方仍可在消息里看到原始数字。
 * @note 用数字字面量而不是 `<windows.h>` 常量：本头被多个 TU 包含，
 *       避免 Winsock/`windows.h` 的包含顺序约束（MinGW 对顺序敏感）。
 */
inline error::ErrorCode MapSystemErrorCode(int code) noexcept {
#if defined(_WIN32)
    // 数值来自 WinError.h / WinSock2.h；WSA 码用 10000+ 段。
    switch (code) {
        case 2:     // ERROR_FILE_NOT_FOUND
        case 3:     // ERROR_PATH_NOT_FOUND
            return error::ErrorCode::kNotFound;
        case 5:     // ERROR_ACCESS_DENIED
        case 19:    // ERROR_WRITE_PROTECT
        case 32:    // ERROR_SHARING_VIOLATION
        case 33:    // ERROR_LOCK_VIOLATION
        case 10013: // WSAEACCES
            return error::ErrorCode::kPermissionDenied;
        case 80:   // ERROR_FILE_EXISTS
        case 183:  // ERROR_ALREADY_EXISTS
        case 10048: // WSAEADDRINUSE
            return error::ErrorCode::kAlreadyExists;
        case 17:  // ERROR_NOT_SAME_DEVICE
        case 21:  // ERROR_NOT_READY
            return error::ErrorCode::kFailedPrecondition;
        case 6:    // ERROR_INVALID_HANDLE
        case 87:   // ERROR_INVALID_PARAMETER
        case 123:  // ERROR_INVALID_NAME
        case 267:  // ERROR_DIRECTORY（POSIX ENOTDIR 的等价物：路径中间段不是目录）
        case 10022: // WSAEINVAL
        case 10038: // WSAENOTSOCK
            return error::ErrorCode::kInvalidArgument;
        case 8:    // ERROR_NOT_ENOUGH_MEMORY
        case 14:   // ERROR_OUTOFMEMORY
        case 39:   // ERROR_HANDLE_DISK_FULL
        case 112:  // ERROR_DISK_FULL
        case 1450: // ERROR_NO_SYSTEM_RESOURCES
            return error::ErrorCode::kResourceExhausted;
        case 1460:  // ERROR_TIMEOUT
        case 10060: // WSAETIMEDOUT
            return error::ErrorCode::kTimeout;
        case 995:  // ERROR_OPERATION_ABORTED
        case 1223: // ERROR_CANCELLED
            return error::ErrorCode::kCancelled;
        case 10050: // WSAENETDOWN
        case 10051: // WSAENETUNREACH
        case 10053: // WSAECONNABORTED
        case 10054: // WSAECONNRESET
        case 10057: // WSAENOTCONN
        case 10058: // WSAESHUTDOWN
        case 10061: // WSAECONNREFUSED
        case 10065: // WSAEHOSTUNREACH
            return error::ErrorCode::kUnavailable;
        case 50:    // ERROR_NOT_SUPPORTED
        case 10045: // WSAEOPNOTSUPP
            return error::ErrorCode::kPlatformUnsupported;
        case 1392: // ERROR_FILE_CORRUPT
            return error::ErrorCode::kCorruption;
        default:
            return error::ErrorCode::kIOError;
    }
#else
    switch (code) {
        case ENOENT:
            return error::ErrorCode::kNotFound;
        case EACCES:
        case EPERM:
            return error::ErrorCode::kPermissionDenied;
        case EEXIST:
            return error::ErrorCode::kAlreadyExists;
        case EXDEV:
        case EROFS:
            return error::ErrorCode::kFailedPrecondition;
        case EINVAL:
        case EBADF:
        case ENOTSOCK:
        case EISDIR:
        case ENOTDIR:
        case ENAMETOOLONG:
        case ELOOP:
            return error::ErrorCode::kInvalidArgument;
        case ENOMEM:
        case EMFILE:
        case ENFILE:
        case ENOSPC:
            return error::ErrorCode::kResourceExhausted;
        case ETIMEDOUT:
            return error::ErrorCode::kTimeout;
        case ECANCELED:
            return error::ErrorCode::kCancelled;
        case EPIPE:
        case ECONNRESET:
        case ECONNABORTED:
        case ENOTCONN:
        case ECONNREFUSED:
        case ENETUNREACH:
        case EHOSTUNREACH:
        case ENETDOWN:
            return error::ErrorCode::kUnavailable;
        case ENOSYS:
#if defined(ENOTSUP)
        case ENOTSUP:
#endif
            return error::ErrorCode::kPlatformUnsupported;
        default:
            return error::ErrorCode::kIOError;
    }
#endif
}

/**
 * @brief 构造「某次平台操作失败」的错误对象。
 *
 * @param operation [in] 操作名（如 `"AtomicRename"`），用于日志检索；借用，函数内复制。
 * @param code      [in] 平台错误码（含义同 `MapSystemErrorCode`）；0 视为未知失败。
 * @param context   [in] 可选的上下文（如 `"from=..., to=..."`），可空；借用，函数内复制。
 * @return 非空 `ErrorPtr`：
 * - 映射为 `kPlatformUnsupported` 时返回 `PlatformAbilityError`（能力名 =
 *   `operation`），调用方可用 `LogPlatformAbilityAndShouldContinue()` 决定降级；
 * - 其他码返回带 `ErrorCode` 的叶子错误，消息形如
 *   `"AtomicRename failed: from=..., to=...: code=2 (No such file or directory)"`。
 *
 * @note 本函数只在**严格用法**（`err != nullptr`）下被调用；宽松用法必须在
 *       调用前短路，避免无谓的分配与系统文本格式化。
 */
inline error::ErrorPtr MakeSystemError(std::string_view operation, int code,
                                       std::string_view context = {}) {
    const error::ErrorCode mapped = MapSystemErrorCode(code);
    // step1: 拼上下文 + 原始码 + 系统文本；原始码保留，便于对照 strace/文档。
    std::string detail;
    if (!context.empty()) {
        detail += context;
        detail += ": ";
    }
    detail += "code=";
    detail += std::to_string(code);
    const std::string text = LastErrorMessage(code);
    if (!text.empty()) {
        detail += " (";
        detail += text;
        detail += ')';
    }
    // step2: 平台能力缺失走专门的错误类型（与普通 IO 失败区分，见 code.hpp）。
    if (mapped == error::ErrorCode::kPlatformUnsupported) {
        return error::PlatformAbilityError(operation, detail);
    }
    // step3: 其余按普通叶子错误返回，码已归一。
    std::string message(operation);
    message += " failed: ";
    message += detail;
    return error::NewError(std::move(message), mapped);
}

}  // namespace detail
}  // namespace go2cpp::platform
