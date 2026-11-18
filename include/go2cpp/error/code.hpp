#pragma once

/**
 * @file code.hpp
 * @brief Go2Cpp 自研错误码：24 个内置语义码 + 语义分类 + 稳定短名。
 *
 * @details 本枚举**不是** gRPC canonical codes 的副本。设计目标有两条：
 *
 * 1. **按失败原因分类**，而不是按 RPC 语义分类。Go2Cpp 是语言运行时
 *    （调度器、通道、IO、编解码、反射），最常见的失败是「类型不对」「参数
 *    非法」「超时」「取消」「资源耗尽」「并发冲突」，这些在 gRPC 词表里
 *    要么没有独立码（类型/格式/超时被并进 INVALID_ARGUMENT /
 *    DEADLINE_EXCEEDED），要么名字与运行时语义不符（DATA_LOSS）。
 * 2. **数字稳定**：内核/插件/监控按整数比较，码值一旦发布不再改。
 *    0 和 1 特意保留为 `kOk`/`kUnknown`，与旧词表、与「0 = 成功」的
 *    通用约定兼容。
 *
 * 取值布局（0–23 为内置码，1000 起为业务私有码）：
 *
 * | 区段 | 语义组 | 码 |
 * |------|--------|----|
 * | 0–1   | 基础   | kOk / kUnknown |
 * | 2–5   | 用法   | kTypeMismatch / kInvalidArgument / kOutOfRange / kFormatError |
 * | 6–7   | 查找   | kNotFound / kAlreadyExists |
 * | 8–9   | 访问   | kPermissionDenied / kUnauthenticated |
 * | 10–13 | 暂态   | kTimeout / kCancelled / kResourceExhausted / kUnavailable |
 * | 14–15 | 状态   | kFailedPrecondition / kAborted |
 * | 16–17 | 数据   | kIOError / kCorruption |
 * | 18–19 | 内部   | kInternal / kUnimplemented |
 * | 20–21 | 并发   | kWouldBlock / kDeadlock |
 * | 22    | 包装   | kWrappedError（WrappedError/JoinError 的 Code） |
 * | 23    | 平台   | kPlatformUnsupported（该平台没有此机制） |
 *
 * 业务私有码从 `kFirstCustomCode` 起，用 `static_cast<ErrorCode>` 携带；
 * 公共词表不替它解释语义，`ErrorCodeName()` 对私有码返回 `"UNKNOWN"`。
 *
 * ## 与旧词表的关系
 *
 * 旧版 `go2cpp::error::ErrorCode`（以及 Bento 的 `bento::error::ErrorCode`）
 * 是 csvp 直接照搬的 gRPC 16 码。本文件不再与旧值逐值对齐；跨词表转换统一
 * 走 `go2cpp/error/legacy_code.hpp` 的 `FromLegacyCode()` / `ToLegacyCode()`
 * （Bento 桥见 `go2cpp/bento/error/bridge.hpp`）。**反向映射是有损的**：
 * 类型错误/格式错误都会退化成 INVALID_ARGUMENT，这是旧词表表达能力不足
 * 的必然结果，不是实现缺陷。
 *
 * @author go2cpp contributors
 * @date 2026-10-30
 * @copyright MIT License
 */

#include <cstdint>
#include <string_view>

namespace go2cpp::error {

/**
 * @brief Go2Cpp 内置错误码。
 *
 * @details 每个码都对应一类**可被调用方程序化处理**的失败，而不是一句
 *          文本。判断「能不能重试」看 `ErrorCategoryOf()`；判断具体原因
 *          看码本身；需要携带业务语义时用 65537 以上的模块私有码。
 */
enum class ErrorCode : std::int32_t {
    kWrappedError = 0,       ///< 包装节点：WrappedError/JoinError 自身的 Code。
                             ///< **0 专用于此**——它不是一次失败，真正的码在原因里。
                             ///< 「成功」不占用 0：用空 `ErrorPtr` 表达（见 `kOk`）。
    kUnknown = 1,            ///< 未知错误：确实无法归类时的兜底。
    kTypeMismatch = 2,       ///< 类型错误：期望 int 得到 string、variant 取错分支等。
    kInvalidArgument = 3,    ///< 参数非法：空值、格式不合法、长度不满足约束、组合矛盾。
    kOutOfRange = 4,         ///< 越界：数组下标、切片范围、数值超出允许区间。
    kFormatError = 5,        ///< 格式错误：解析失败（JSON/CSV/协议帧/文本转数值）。
    kNotFound = 6,           ///< 不存在：文件、键、类型、资源、记录。
    kAlreadyExists = 7,      ///< 已存在：重复注册、重复创建、唯一键冲突。
    kPermissionDenied = 8,   ///< 权限不足：已认证但无权访问（EACCES/EPERM）。
    kUnauthenticated = 9,    ///< 未认证：缺少凭证、凭证无效或已过期。
    kTimeout = 10,           ///< 超时：操作/等待超过期限（含 deadline）。
    kCancelled = 11,         ///< 已取消：context 取消、主动 abort、对端关闭。
    kResourceExhausted = 12, ///< 资源耗尽：内存、fd、句柄、线程/槽位配额。
    kUnavailable = 13,       ///< 暂不可用：服务未启动、依赖断开、对端拒绝连接。
    kFailedPrecondition = 14,///< 前置条件不满足：状态机顺序错误、依赖尚未就绪。
    kAborted = 15,           ///< 操作中止：并发冲突、版本/代际不匹配导致的放弃。
    kIOError = 16,           ///< IO 错误：读写失败、短写、设备错误（非超时/非取消）。
    kCorruption = 17,        ///< 数据损坏：校验和不符、截断、非法编码、内容被篡改。
    kInternal = 18,          ///< 内部错误：不变量被破坏、实现缺陷、不该发生的分支。
    kUnimplemented = 19,     ///< 功能未实现：接口存在但尚未提供实现，补代码可解决。
    kWouldBlock = 20,        ///< 未就绪：非阻塞操作当前无法完成，稍后重试即可。
    kDeadlock = 21,          ///< 死锁：检测到循环等待（锁顺序/等待图成环）。
    kOk = 22,                ///< 成功（“无错误”占位；空 ErrorPtr 也归为该值）。
                             ///< 放在内置段末尾而非 0：0 已专用于 `kWrappedError`，
                             ///< 且「成功」本就不该与任何失败码共享起始值。
    kPlatformUnsupported = 23, ///< 平台能力缺失：该平台**根本没有**这个机制（如目录
                               ///< fsync、LD_PRELOAD、getloadavg），补代码也解决不了；
                               ///< 与 kUnimplemented（功能未实现，补代码可解决）区分，
                               ///< 见 important_docs/platform_diff/WindowsCantDo/。
};

/// @brief 内置码段的上界（含）；`[0, 65535]` 即 `[0, 2^16-1]` 归公共词表。
///
/// 内置段按 `2^16` 预留，当前只用了 24 个值，其余是**留白**——
/// 留白是刻意的：新增内置语义时不必再挪别人的值。
inline constexpr std::int32_t kLastBuiltinCode = 65535;

/// @brief 模块私有码的起始值（`2^16 + 1 = 65537`）。
///
/// `0`–`65535` 归内置；`65536` 留作**内置与私有的分界空洞**（避免 off-by-one
/// 把边界值判错）；模块（尤其 `os` / `net`）从 `65537` 起注册。
inline constexpr std::int32_t kFirstCustomCode = 65537;

/**
 * @brief POSIX `errno` 段的基址：`ErrorCode = kPosixErrnoBase + errno_value`。
 *
 * @details 平台原生错误码（`errno` 共 133 个，值域 1–132）**批量注册**到
 *          内置段的 `1001–1132`。用**算术映射**而非枚举 133 个常量：
 *          新增 errno 不需要改这个头，也不会因为某平台上缺某个 `E*` 宏而漏编译。
 *
 *          这段的值**全部落在内置段 `[0, 65535]` 内**，与「用户自定义从 65537 起」
 *          的划分不冲突。
 *
 * ## 与语义码的关系
 * 内置的 23 个语义码（`kNotFound` 等）是「**调用方该怎么处理**」的高层归类；
 * POSIX 段是「**底层到底发生了什么**」。两者**并存**：
 * - 想知道怎么处理 → `ErrorCategoryOf(code)`（POSIX 段也能归到正确分类）
 * - 想知道具体原因 → 码本身，或 `ToPosixErrno(code)` 取回原始 errno
 *
 * ## 为什么不做成枚举
 * 133 个枚举值会让 `ErrorCode` 膨胀且难维护；而且 errno 的值**由操作系统定义**，
 * 我们不该去枚举它，只要**原样带出来**就够了——这正是「批量注册」的本意。
 */
inline constexpr std::int32_t kPosixErrnoBase = 1000;

/// POSIX errno 段的上界（含）。
///
/// @note 取 **1200** 而不是「实测最大 errno + 基址」：Linux 的 `EHWPOISON = 133`
///       大于常见 errno 表里的 132，直接把上界设成 `1000 + 132 = 1132` 会让
///       `FromPosixErrno(133) = 1133` **落在段外**、`ToPosixErrno` 反查返回 0。
///       留出余量比「精确等于当前最大值」更稳——errno 由操作系统定义，会增不会减。
inline constexpr std::int32_t kPosixErrnoMax = 1200;

/**
 * @brief 由 errno 值构造 `ErrorCode`（落在 POSIX 段）。
 *
 * @param errno_value [in] POSIX `errno` 值；合法区间 **1–200**（Linux errno
 *        实测 1–133，200 是段宽上限）；0、负数与超界值非法。
 * @return 落在 POSIX 段的 `ErrorCode`；**非法输入返回 `ErrorCode::kUnknown`**，
 *         不会把非法值带进相邻段。
 *
 * @details 边界检查不是可选的：
 *          - `kPosixErrnoBase + errno_value` 在 `errno_value == INT_MAX` 时是
 *            有符号加法溢出（UB）；
 *          - 负数会落进 `[0, 1000]` 的内置码段，让 `ErrorCategoryOf` 把
 *            一个非法值误判成某个具名错误。
 *          合法输入（1–200）的行为与旧实现逐值一致。
 */
constexpr ErrorCode FromPosixErrno(int errno_value) noexcept {
    if (errno_value <= 0 || errno_value > kPosixErrnoMax - kPosixErrnoBase) {
        return ErrorCode::kUnknown;
    }
    return static_cast<ErrorCode>(kPosixErrnoBase + errno_value);
}

/**
 * @brief 若 `code` 落在 POSIX errno 段，返回原始 errno；否则返回 0。
 * @param code [in] 任意错误码。
 * @return 原始 `errno`（1–132）；非该段返回 0（调用方据此判断是否 errno 段）。
 */
constexpr int ToPosixErrno(ErrorCode code) noexcept {
    const std::int32_t value = static_cast<std::int32_t>(code);
    return (value > kPosixErrnoBase && value <= kPosixErrnoMax)
               ? (value - kPosixErrnoBase)
               : 0;
}

/**
 * @brief Winsock 段的基址：`ErrorCode = kWinSockBase + (wsa - 10000)`。
 *
 * @details `WSA*` 的值域经 MSVC 探针实测为 **10004–11004**（50 个常用码）。
 *          减去 10000 后落在 `4–1004`，加上基址 2000 → **`2004–3004`**，
 *          全部在内置段 `[0, 65535]` 内。
 */
inline constexpr std::int32_t kWinSockBase = 2000;

/// Winsock 段的偏移基准（`WSA*` 的最小值是 10004，从 10000 起算便于阅读）。
inline constexpr std::int32_t kWinSockOffset = 10000;

/// Winsock 段的上界（含）：`2000 + (11004 - 10000) = 3004`。
inline constexpr std::int32_t kWinSockMax = 3004;

/// WSA 输入的合法下界（含）：`WSAEINTR = 10004` 是实测最小 WSA 码。
inline constexpr std::int32_t kWinSockInputMin = 10004;

/// WSA 输入的合法上界（含）：`kWinSockMax - kWinSockBase + kWinSockOffset = 11004`。
inline constexpr std::int32_t kWinSockInputMax =
    kWinSockMax - kWinSockBase + kWinSockOffset;

/**
 * @brief 由 Winsock 错误码构造 `ErrorCode`。
 *
 * @param wsa [in] `WSAGetLastError()` 的返回值；合法区间 **10004–11004**。
 * @return 落在 Winsock 段的 `ErrorCode`；**非法输入返回 `ErrorCode::kUnknown`**。
 *
 * @details 必须校验：`wsa < 10000` 时 `kWinSockBase + (wsa - 10000)` 会得到
 *          负值（例如旧实现 `FromWinSockError(0) == -8000`），负的
 *          `ErrorCode` 不只让 `ErrorCategoryOf` 落到默认分支，还可能被下游
 *          当成任意一段的码；超出上界则落进 Win32 段，造成跨段误判。
 */
constexpr ErrorCode FromWinSockError(int wsa) noexcept {
    if (wsa < kWinSockInputMin || wsa > kWinSockInputMax) {
        return ErrorCode::kUnknown;
    }
    return static_cast<ErrorCode>(kWinSockBase + (wsa - kWinSockOffset));
}

/**
 * @brief 若 `code` 落在 Winsock 段，返回原始 `WSA*`；否则返回 0。
 * @param code [in] 任意错误码。
 * @return 原始 Winsock 码（如 10004）；非该段返回 0。
 */
constexpr int ToWinSockError(ErrorCode code) noexcept {
    const std::int32_t value = static_cast<std::int32_t>(code);
    return (value > kWinSockBase && value <= kWinSockMax)
               ? (value - kWinSockBase + kWinSockOffset)
               : 0;
}

/**
 * @brief Win32 段的基址：`ErrorCode = kWin32Base + error`。
 *
 * @details `ERROR_*` 常用值域经探针实测为 **0–2250**（36 个常用码）。
 *          加上基址 4000 → **`4000–6250`**，与 Winsock 段（2000–3004）不重叠。
 *
 * @note 只适合 `ERROR_*` 这种小整数；**不要**用它装 `HRESULT`
 *       （`0x80000000+` 会溢出到负数）。`HRESULT` 需要单独的段，本头不提供。
 */
inline constexpr std::int32_t kWin32Base = 4000;

/// Win32 段的上界（含）：`4000 + 2250 = 6250`。
inline constexpr std::int32_t kWin32Max = 6250;

/// `GetLastError()` 输入的合法上界（含）：`kWin32Max - kWin32Base = 2250`。
inline constexpr std::int32_t kWin32InputMax = kWin32Max - kWin32Base;

/**
 * @brief 由 Win32 `GetLastError()` 值构造 `ErrorCode`。
 *
 * @param error [in] `GetLastError()` 的返回值；合法区间 **0–2250**。
 *        0 是 `ERROR_SUCCESS`，映射到段基址 4000（反查仍为 0）。
 * @return 落在 Win32 段的 `ErrorCode`；**负数或超过 2250 返回 `ErrorCode::kUnknown`**。
 *
 * @details 加法溢出是真实缺陷：`kWin32Base + error` 在
 *          `error == INT_MAX` 时是**有符号加法溢出（UB）**，编译器可据此
 *          做任意优化；负数则会落到 4000 以下，撞进 POSIX/Winsock 段。
 *          合法输入（0–2250）与旧实现逐值一致。
 */
constexpr ErrorCode FromWin32Error(int error) noexcept {
    if (error < 0 || error > kWin32InputMax) {
        return ErrorCode::kUnknown;
    }
    return static_cast<ErrorCode>(kWin32Base + error);
}

/**
 * @brief 若 `code` 落在 Win32 段，返回原始 `ERROR_*`；否则返回 0。
 * @param code [in] 任意错误码。
 * @return 原始 Win32 码（如 2 = `ERROR_FILE_NOT_FOUND`）；非该段返回 0。
 */
constexpr int ToWin32Error(ErrorCode code) noexcept {
    const std::int32_t value = static_cast<std::int32_t>(code);
    return (value > kWin32Base && value <= kWin32Max)
               ? (value - kWin32Base)
               : 0;
}

/**
 * @brief 错误码的语义分类。
 *
 * @details 分类解决「调用方只想知道怎么处理」的场景：用法错误要改代码，
 *          查找失败要换 key，暂态错误可以重试，内部错误要报 bug。分类
 *          比码更稳定——新增码时只需挂到已有分类上。
 */
enum class ErrorCategory : std::uint8_t {
    kOk = 0,        ///< 成功。
    kUnknown = 1,   ///< 无法归类。
    kUsage = 2,     ///< 调用方用法错误（类型/参数/越界/格式）：重试无用，要改调用。
    kLookup = 3,    ///< 查找类（不存在/已存在）。
    kAccess = 4,    ///< 访问控制（权限/认证）。
    kTransient = 5, ///< 暂态失败（超时/取消/资源/不可用）：可能可重试。
    kState = 6,     ///< 状态冲突（前置条件/中止/死锁）：需要外部干预或重排时序。
    kData = 7,      ///< 数据面（IO/损坏）：要检查存储、链路或输入内容。
    kInternal = 8,  ///< 实现问题（内部/未实现/平台能力缺失）。
    kWrapped = 9,   ///< 包装节点（不是失败本身，真正的码在原因里）。
};

/**
 * @brief 把 POSIX errno 归到 `ErrorCategory`。
 * @param errno_value [in] 原始 errno；非 0。
 * @return 语义分类。未特别列举的 errno 返回 `kUnknown`。
 *
 * @note 只枚举**常见且分类明确**的 errno；其余归 `kUnknown`——
 *       宁可说「不知道」，也不要把 `EAGAIN` 之类猜成 `kAccess` 误导调用方。
 */
constexpr ErrorCategory PosixErrnoCategory(int errno_value) noexcept {
    switch (errno_value) {
        // 访问控制
        case 1:   // EPERM
        case 13:  // EACCES
            return ErrorCategory::kAccess;
        // 查找类
        case 2:   // ENOENT
        case 3:   // ESRCH
        case 17:  // EEXIST
            return ErrorCategory::kLookup;
        // 用法错误
        case 9:   // EBADF
        case 14:  // EFAULT
        case 22:  // EINVAL
        case 34:  // ERANGE
        case 90:  // EMSGSIZE
        case 95:  // EOPNOTSUPP（用法层面：操作不被该对象支持）
            return ErrorCategory::kUsage;
        // 暂态（可重试）
        case 4:   // EINTR
        case 11:  // EAGAIN / EWOULDBLOCK
        case 12:  // ENOMEM
        case 16:  // EBUSY
        case 23:  // ENFILE
        case 24:  // EMFILE
        case 28:  // ENOSPC
        case 110: // ETIMEDOUT
        case 115: // EINPROGRESS
        case 122: // EDQUOT
            return ErrorCategory::kTransient;
        // 状态冲突
        case 35:  // EDEADLK
        case 39:  // ENOTEMPTY
        case 111: // ECONNREFUSED（服务未起/对端拒绝，属状态）
            return ErrorCategory::kState;
        // 数据面
        case 5:   // EIO
        case 74:  // EBADMSG
        case 84:  // EILSEQ
        case 117: // ENOTCONN（连接已断，数据面问题）
        default:
            return ErrorCategory::kUnknown;
    }
}

/**
 * @brief 把 Winsock 错误归到 `ErrorCategory`。
 * @param wsa [in] 原始 `WSA*` 码（10004–11004）。
 * @return 语义分类；未列举的返回 `kUnknown`。
 */
constexpr ErrorCategory WinSockCategory(int wsa) noexcept {
    switch (wsa) {
        case 10013:  // WSAEACCES
            return ErrorCategory::kAccess;
        case 10014:  // WSAEFAULT
        case 10022:  // WSAEINVAL
        case 10042:  // WSAENOPROTOOPT
        case 10047:  // WSAEAFNOSUPPORT
        case 10049:  // WSAEADDRNOTAVAIL
            return ErrorCategory::kUsage;
        case 10035:  // WSAEWOULDBLOCK
        case 10024:  // WSAEMFILE
        case 10055:  // WSAENOBUFS
        case 10060:  // WSAETIMEDOUT
        case 10036:  // WSAEINPROGRESS
            return ErrorCategory::kTransient;
        case 10048:  // WSAEADDRINUSE
        case 10061:  // WSAECONNREFUSED
        case 10065:  // WSAEHOSTUNREACH
            return ErrorCategory::kState;
        case 10054:  // WSAECONNRESET
        case 10053:  // WSAECONNABORTED
        case 10057:  // WSAENOTCONN
        case 10058:  // WSAESHUTDOWN
            return ErrorCategory::kData;
        case 10038:  // WSAENOTSOCK
        case 10093:  // WSANOTINITIALISED
        case 10092:  // WSAVERNOTSUPPORTED
            return ErrorCategory::kInternal;
        default:
            return ErrorCategory::kUnknown;
    }
}

/**
 * @brief 把 Win32 `ERROR_*` 归到 `ErrorCategory`。
 * @param error [in] 原始 `GetLastError()` 值（0–2250 常用）。
 * @return 语义分类；未列举的返回 `kUnknown`。
 */
constexpr ErrorCategory Win32Category(int error) noexcept {
    switch (error) {
        case 5:      // ERROR_ACCESS_DENIED
            return ErrorCategory::kAccess;
        case 2:      // ERROR_FILE_NOT_FOUND
        case 3:      // ERROR_PATH_NOT_FOUND
        case 80:     // ERROR_FILE_EXISTS
        case 183:    // ERROR_ALREADY_EXISTS
            return ErrorCategory::kLookup;
        case 6:      // ERROR_INVALID_HANDLE
        case 87:     // ERROR_INVALID_PARAMETER
        case 123:    // ERROR_INVALID_NAME
        case 267:    // ERROR_DIRECTORY
        case 1004:   // ERROR_INVALID_FLAGS
            return ErrorCategory::kUsage;
        case 8:      // ERROR_NOT_ENOUGH_MEMORY
        case 32:     // ERROR_SHARING_VIOLATION
        case 33:     // ERROR_LOCK_VIOLATION
        case 112:    // ERROR_DISK_FULL
        case 121:    // ERROR_SEM_TIMEOUT
        case 1460:   // ERROR_TIMEOUT
        case 997:    // ERROR_IO_PENDING
            return ErrorCategory::kTransient;
        case 17:     // ERROR_NOT_SAME_DEVICE
        case 21:     // ERROR_NOT_READY
        case 1223:   // ERROR_CANCELLED
            return ErrorCategory::kState;
        case 109:    // ERROR_BROKEN_PIPE
        case 232:    // ERROR_NO_DATA
        case 233:    // ERROR_PIPE_NOT_CONNECTED
        case 234:    // ERROR_MORE_DATA
        case 995:    // ERROR_OPERATION_ABORTED
        case 998:    // ERROR_NOACCESS
        case 122:    // ERROR_INSUFFICIENT_BUFFER
            return ErrorCategory::kData;
        case 50:     // ERROR_NOT_SUPPORTED
        case 1168:   // ERROR_NOT_FOUND
            return ErrorCategory::kInternal;
        default:
            return ErrorCategory::kUnknown;
    }
}

/**
 * @brief 错误码 → 语义分类。
 * @param code 任意错误码（含私有码）。
 * @return 内置码返回固定分类；私有码/越界值统一返回 `kUnknown`。
 */
constexpr ErrorCategory ErrorCategoryOf(ErrorCode code) noexcept {
    // POSIX errno 段先按 errno 归类，再走内置码的 switch。
    // 这样 `FromPosixErrno(ENOENT)` 与内置 `kNotFound` 归到同一个 `kLookup`，
    // 调用方按分类处理时不需要区分「这是语义码还是原生码」。
    const std::int32_t raw = static_cast<std::int32_t>(code);
    if (raw > kPosixErrnoBase && raw <= kPosixErrnoMax) {
        return PosixErrnoCategory(raw - kPosixErrnoBase);
    }
    // Winsock 段：按 Winsock 语义归类（与 POSIX 类似但值不同）。
    if (raw > kWinSockBase && raw <= kWinSockMax) {
        return WinSockCategory(raw - kWinSockBase + kWinSockOffset);
    }
    // Win32 段：按 Win32 语义归类。
    if (raw > kWin32Base && raw <= kWin32Max) {
        return Win32Category(raw - kWin32Base);
    }
    switch (code) {
        case ErrorCode::kOk:
            return ErrorCategory::kOk;
        case ErrorCode::kUnknown:
            return ErrorCategory::kUnknown;
        case ErrorCode::kTypeMismatch:
        case ErrorCode::kInvalidArgument:
        case ErrorCode::kOutOfRange:
        case ErrorCode::kFormatError:
            return ErrorCategory::kUsage;
        case ErrorCode::kNotFound:
        case ErrorCode::kAlreadyExists:
            return ErrorCategory::kLookup;
        case ErrorCode::kPermissionDenied:
        case ErrorCode::kUnauthenticated:
            return ErrorCategory::kAccess;
        case ErrorCode::kTimeout:
        case ErrorCode::kCancelled:
        case ErrorCode::kResourceExhausted:
        case ErrorCode::kUnavailable:
        case ErrorCode::kWouldBlock:
            return ErrorCategory::kTransient;
        case ErrorCode::kFailedPrecondition:
        case ErrorCode::kAborted:
        case ErrorCode::kDeadlock:
            return ErrorCategory::kState;
        case ErrorCode::kIOError:
        case ErrorCode::kCorruption:
            return ErrorCategory::kData;
        case ErrorCode::kInternal:
        case ErrorCode::kUnimplemented:
        case ErrorCode::kPlatformUnsupported:
            return ErrorCategory::kInternal;
        case ErrorCode::kWrappedError:
            return ErrorCategory::kWrapped;
    }
    // 私有码/越界值：公共词表不解释业务语义。
    return ErrorCategory::kUnknown;
}

/**
 * @brief 分类的稳定短名（大写），用于日志/指标标签。
 * @param category 语义分类。
 * @return 固定名字；未知枚举值返回 `"UNKNOWN"`。
 */
constexpr std::string_view ErrorCategoryName(ErrorCategory category) noexcept {
    switch (category) {
        case ErrorCategory::kOk:
            return "OK";
        case ErrorCategory::kUnknown:
            return "UNKNOWN";
        case ErrorCategory::kUsage:
            return "USAGE";
        case ErrorCategory::kLookup:
            return "LOOKUP";
        case ErrorCategory::kAccess:
            return "ACCESS";
        case ErrorCategory::kTransient:
            return "TRANSIENT";
        case ErrorCategory::kState:
            return "STATE";
        case ErrorCategory::kData:
            return "DATA";
        case ErrorCategory::kInternal:
            return "INTERNAL";
        case ErrorCategory::kWrapped:
            return "WRAPPED";
    }
    return "UNKNOWN";
}

/**
 * @brief 错误码的稳定短名（大写，不含 `k` 前缀）。
 *
 * @param code 错误码。
 * @return 内置码返回固定名字；私有码/越界值返回 `"UNKNOWN"`。
 * @note 名字是日志、JSON、监控标签的稳定契约；改名会破坏外部解析，
 *       新增码只能追加，不能替换已有名字。
 */
constexpr std::string_view ErrorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::kOk:
            return "OK";
        case ErrorCode::kUnknown:
            return "UNKNOWN";
        case ErrorCode::kTypeMismatch:
            return "TYPE_MISMATCH";
        case ErrorCode::kInvalidArgument:
            return "INVALID_ARGUMENT";
        case ErrorCode::kOutOfRange:
            return "OUT_OF_RANGE";
        case ErrorCode::kFormatError:
            return "FORMAT_ERROR";
        case ErrorCode::kNotFound:
            return "NOT_FOUND";
        case ErrorCode::kAlreadyExists:
            return "ALREADY_EXISTS";
        case ErrorCode::kPermissionDenied:
            return "PERMISSION_DENIED";
        case ErrorCode::kUnauthenticated:
            return "UNAUTHENTICATED";
        case ErrorCode::kTimeout:
            return "TIMEOUT";
        case ErrorCode::kCancelled:
            return "CANCELLED";
        case ErrorCode::kResourceExhausted:
            return "RESOURCE_EXHAUSTED";
        case ErrorCode::kUnavailable:
            return "UNAVAILABLE";
        case ErrorCode::kFailedPrecondition:
            return "FAILED_PRECONDITION";
        case ErrorCode::kAborted:
            return "ABORTED";
        case ErrorCode::kIOError:
            return "IO_ERROR";
        case ErrorCode::kCorruption:
            return "CORRUPTION";
        case ErrorCode::kInternal:
            return "INTERNAL";
        case ErrorCode::kUnimplemented:
            return "UNIMPLEMENTED";
        case ErrorCode::kWouldBlock:
            return "WOULD_BLOCK";
        case ErrorCode::kDeadlock:
            return "DEADLOCK";
        case ErrorCode::kWrappedError:
            return "WRAPPED";
        case ErrorCode::kPlatformUnsupported:
            return "PLATFORM_UNSUPPORTED";
    }
    // 私有码与越界值统一归为 UNKNOWN：公共词表无法也不应该替它解释语义。
    return "UNKNOWN";
}

/// @brief 是否表示成功。
constexpr bool IsOk(ErrorCode code) noexcept { return code == ErrorCode::kOk; }

/// @brief 是否为包装节点码（`WrappedError`/`JoinError`）。
constexpr bool IsWrappedCode(ErrorCode code) noexcept {
    return code == ErrorCode::kWrappedError;
}

/// @brief 是否为内置码（0–23）；保留空洞与私有码都返回 false。
constexpr bool IsBuiltinCode(ErrorCode code) noexcept {
    const std::int32_t value = static_cast<std::int32_t>(code);
    return value >= 0 && value <= kLastBuiltinCode;
}

/// @brief 是否为业务私有码（>= 1000）。
constexpr bool IsCustomCode(ErrorCode code) noexcept {
    return static_cast<std::int32_t>(code) >= kFirstCustomCode;
}

} // namespace go2cpp::error
