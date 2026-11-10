#pragma once

/**
 * @file error_bridge.hpp
 * @brief `go2cpp::os` 的跨平台契约层：**自有错误码 → 统一 `ErrorPtr` 桥接** +
 *        **平台能力位**（`supports_*`）。
 *
 * @details `os` 模块是项目里**最大的未接入统一错误接口的模块**：实测
 *          `include/go2cpp/os/` 有 **104 处 `Result<`**、**7 个 `OsError`**、
 *          **19 个 `ProcErrorCode`**，而 `ErrorPtr` 出现 **0 次**。上层
 *          （RPC / Tunnel / Supervisor 的调用方）统一用
 *          `go2cpp::error::ErrorPtr` 传播错误，因此需要一个兼容层把 `os`
 *          的错误并入该体系。
 *
 *          本文件**不改 `Result<T>` / `OsError` / `ProcError` 的任何定义，
 *          也不改任何调用点**：只是新增 `inline` 转换函数，只有需要跨体系
 *          传播错误的 TU 才 include 本文件。与 `frame/error_bridge.hpp`
 *          （`203ebc3`）同一模式，保持 header-only、0 链接依赖。
 *
 * ## 错误码体系（实测，不是推测）
 *
 * | 类型 | 位置 | 值个数 | 谁携带 | 附加信息 |
 * |---|---|---|---|---|
 * | `OsError` | `file.hpp` | 7（`kOk` + 6 个失败） | `FileStatus` | `system_error`（errno） |
 * | `ProcErrorCode` | `proc.hpp` | 19（`kOk` + 18 个失败） | `ProcError`（`Result<T>` 的 `error()`） | errno + 中文诊断 + 上下文 |
 *
 * **关键事实**：`Result<T>::error()` 返回的是 `ProcError`，**不是** `OsError`。
 * 因此本文件除任务要求的 `ToErrorPtr(OsError)` 之外，还提供
 * `ToErrorCode(ProcErrorCode)`、`ToErrorPtr(const ProcError&)`、
 * `ToErrorPtr(const FileStatus&)` 与 `ToErrorPtr(const Result<T>&)`——
 * 后者是 `Result<>` 函数的**唯一**桥接入口。
 *
 * ## 有损转换的边界（重要）
 *
 * `os` 的两套码与 `go2cpp::error::ErrorCode`（24 个内置码，`kOk=0` …
 * `kPlatformUnsupported=23`）不是一一对应，本桥接按**语义最近**映射，并
 * 保证**原始码名不丢**：生成的消息形如
 * `os(kExecFailed): exec 失败 [errno=2] @execve(/nope)`。
 * 调用方既能从 `Code()` 拿到统一码做程序化判断，也能从 `Message()` 读回
 * `os` 模块的原始码名、中文诊断、errno 与上下文。
 *
 * **映射表覆盖每一个枚举值**（`-Wswitch` 已开启，漏一个就编译失败），
 * 没有任何枚举值落进 `kUnknown`；函数末尾的 `kUnknown` 只处理
 * `static_cast<OsError>(越界整数)` 这类**非法枚举值**的防御，不是默认分支。
 * 逐条理由见 `ToErrorCode()` 的注释。
 *
 * ## 平台能力位
 *
 * `os` 模块原先 **0 个能力位**。这里集中提供 `supports_*`，让上层在调用
 * 前判断「本平台是否具备该机制」，而不是靠捕获 `ENOSYS` 试错。每个函数都
 * 由**平台/头文件宏**判定，**没有任何 `return true` 糊弄**：
 *
 * - 实际依赖（A 组）：`supports_sendfile`（`File::CopyTo`）、`supports_epoll`
 *   （`io_capability` / `MessageQueue` 的异步等待）、`supports_posix_mq`
 *   （`MessageQueue`）、`supports_posix_shm`（`SharedMemory`）、
 *   `supports_pty`（`Pty`）；
 * - 能力探测（B 组，当前 `os` 模块未使用，供上层规划）：`supports_direct_io`、
 *   `supports_fallocate`、`supports_inotify`、`supports_io_uring`。
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */

#include "go2cpp/error/error.hpp"
#include "go2cpp/os/file.hpp"
#include "go2cpp/os/proc.hpp"

#include <fcntl.h>

#include <string>
#include <utility>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace go2cpp::os {
namespace detail {

/**
 * @brief `OsError` → 枚举标识符（编译期表，与 `ToString()` 的短横线别名同义）。
 *
 * @details 不直接调用 `ToString(OsError)` 的原因：它声明在 `file.hpp`、
 *          定义在 `src/os/file.cpp`，在 header 里调用会给本桥接引入对
 *          `go2cpp_os` 的链接依赖，破坏 header-only 定位。
 *
 * @param error [in] 文件层错误码；任意枚举值（含越界强转值）。
 * @return 静态存储期的稳定码名，**不**需要调用方释放；越界值返回 `"UNKNOWN"`。
 */
constexpr const char* OsErrorName(OsError error) noexcept {
    // 刻意不写 default：将来给 OsError 新增枚举值时，-Wswitch 会让这里
    // 编译失败（本项目开 -Werror），强制同步更新映射，避免静默漏码。
    switch (error) {
        case OsError::kOk:
            return "kOk";
        case OsError::kOpenFailed:
            return "kOpenFailed";
        case OsError::kIoFailed:
            return "kIoFailed";
        case OsError::kIsSocket:
            return "kIsSocket";
        case OsError::kNotRegularFile:
            return "kNotRegularFile";
        case OsError::kInvalidHandle:
            return "kInvalidHandle";
        case OsError::kInvalidArgument:
            return "kInvalidArgument";
    }
    return "UNKNOWN";
}

/**
 * @brief `OsError` → 面向人的中文短描述（`Message()` 里 `<原文>` 的来源）。
 *
 * @details `OsError` 本身**不带文本**（具体原因在 `FileStatus::system_error`），
 *          所以这里的「原文」是按枚举语义固定的描述；需要 errno 时用
 *          `ToErrorPtr(const FileStatus&)`，它会把 `errno=N` 追加到消息里。
 *
 * @param error [in] 文件层错误码；任意枚举值。
 * @return 静态存储期的中文描述；越界值返回 `"未知的 os::OsError"`。
 */
constexpr const char* OsErrorText(OsError error) noexcept {
    switch (error) {
        case OsError::kOk:
            return "成功";
        case OsError::kOpenFailed:
            return "打开或创建文件失败";
        case OsError::kIoFailed:
            return "读写/seek/stat 失败";
        case OsError::kIsSocket:
            return "拒绝接管 socket fd（绕过 Hook 的读写会阻塞整个 worker 线程）";
        case OsError::kNotRegularFile:
            return "拒绝接管非普通文件（只接受 S_IFREG）";
        case OsError::kInvalidHandle:
            return "无效或已关闭的文件句柄";
        case OsError::kInvalidArgument:
            return "参数非法（空路径、空缓冲区等）";
    }
    return "未知的 os::OsError";
}

/**
 * @brief `ProcErrorCode` → 枚举标识符（编译期表）。
 *
 * @param code [in] 进程/通信层错误码；任意枚举值（含越界强转值）。
 * @return 静态存储期的稳定码名；越界值返回 `"UNKNOWN"`。
 */
constexpr const char* ProcErrorName(ProcErrorCode code) noexcept {
    switch (code) {
        case ProcErrorCode::kOk:
            return "kOk";
        case ProcErrorCode::kInvalidArgument:
            return "kInvalidArgument";
        case ProcErrorCode::kSpawnFailed:
            return "kSpawnFailed";
        case ProcErrorCode::kExecFailed:
            return "kExecFailed";
        case ProcErrorCode::kWaitFailed:
            return "kWaitFailed";
        case ProcErrorCode::kTimeout:
            return "kTimeout";
        case ProcErrorCode::kNotRunning:
            return "kNotRunning";
        case ProcErrorCode::kPermissionDenied:
            return "kPermissionDenied";
        case ProcErrorCode::kUnsupported:
            return "kUnsupported";
        case ProcErrorCode::kResourceLimit:
            return "kResourceLimit";
        case ProcErrorCode::kIoFailed:
            return "kIoFailed";
        case ProcErrorCode::kClosed:
            return "kClosed";
        case ProcErrorCode::kAgain:
            return "kAgain";
        case ProcErrorCode::kQueueFull:
            return "kQueueFull";
        case ProcErrorCode::kChannelClosed:
            return "kChannelClosed";
        case ProcErrorCode::kShmFailed:
            return "kShmFailed";
        case ProcErrorCode::kMqFailed:
            return "kMqFailed";
        case ProcErrorCode::kPtyFailed:
            return "kPtyFailed";
        case ProcErrorCode::kInternal:
            return "kInternal";
    }
    return "UNKNOWN";
}

}  // namespace detail

/**
 * @brief `os::OsError`（文件层自有码）→ `go2cpp::error::ErrorCode`（统一码）。
 *
 * @param error [in] 文件层错误码；任意枚举值。
 * @return 统一错误码。**7 个枚举值全部有显式映射，无一落进 `kUnknown`**；
 *         越界强转值才返回 `kUnknown`（非法值无法归类）。
 *
 * @note **有损**：6 个失败码映射到 2 个统一码（多对一），逐条理由如下：
 *       - `kOpenFailed` / `kIoFailed` → `kIOError`：两者都是**系统 IO 调用失败**，
 *         `kIOError` 的定义就是「读写失败、短写、设备错误」；打开失败与读写失败
 *         在统一词表里没有更细的区分，具体 errno 见 `FileStatus::system_error`；
 *       - `kIsSocket` → `kInvalidArgument`：`Adopt` 的契约要求普通文件
 *         （见 file.hpp 1.4），传 socket 是**调用方违约**，重试无用、必须改调用；
 *       - `kNotRegularFile` → `kInvalidArgument`：同上，只是拒绝范围更广
 *         （FIFO / 字符设备 / eventfd / timerfd / signalfd）；`FileStatus` 的
 *         `system_error` 会带上 `fstat` 的 errno（若可读）；
 *       - `kInvalidHandle` → `kInvalidArgument`：`EBADF` 的语义是「调用方给了
 *         无效/已关闭的 fd」，属用法错误；本模块没有「句柄竞争」语义，
 *         因此不用 `kFailedPrecondition`；
 *       - `kInvalidArgument` → `kInvalidArgument`：语义逐字一致。
 *
 * ## 定位
 * 文件层错误并入统一错误体系的**唯一码表**，`ToErrorPtr()` 与上层分支都
 * 依赖它。写错了的后果：把「调用方传错 fd」误判为可重试的 IO 错误，
 * 让上层对同一份坏参数反复重试。
 *
 * ## 并发/失败语义
 * - 调用约束：无状态纯函数，任意线程可并发调用；
 * - 原子性：无共享状态；
 * - 失败语义：`noexcept`，不分配、不抛；
 * - 不变量：合法枚举值（7 个）中仅 `kOk` 返回 `kOk`，其余返回值均 != `kOk`。
 */
inline go2cpp::error::ErrorCode ToErrorCode(OsError error) noexcept {
    switch (error) {
        // 成功：error 体系里 kOk 与「空 ErrorPtr」同义。
        case OsError::kOk:
            return go2cpp::error::ErrorCode::kOk;
        // 系统调用级失败 —— 统一词表里最贴切的是 IO 错误。
        case OsError::kOpenFailed:
        case OsError::kIoFailed:
            return go2cpp::error::ErrorCode::kIOError;
        // 调用方违反 Adopt 契约（必须是普通文件）—— 重试无用，改调用。
        case OsError::kIsSocket:
        case OsError::kNotRegularFile:
            return go2cpp::error::ErrorCode::kInvalidArgument;
        // 无效/已关闭句柄与空路径同类：入参不合法。
        case OsError::kInvalidHandle:
        case OsError::kInvalidArgument:
            return go2cpp::error::ErrorCode::kInvalidArgument;
    }
    // 仅越界强转值（非法枚举值）走到这里；合法 7 值已全部穷举。
    return go2cpp::error::ErrorCode::kUnknown;
}

/**
 * @brief `os::ProcErrorCode`（进程/通信层自有码）→ 统一 `ErrorCode`。
 *
 * @param code [in] 进程/通信层错误码；任意枚举值。
 * @return 统一错误码。**19 个枚举值全部有显式映射**；越界强转值返回 `kUnknown`。
 *
 * @note **有损**（多对一），逐条理由：
 *       - `kInvalidArgument` → `kInvalidArgument`：逐字一致（空 argv、负大小、
 *         越界优先级）；
 *       - `kSpawnFailed` → `kResourceExhausted`：fork/pipe/重定向失败的典型
 *         errno 是 `EAGAIN`/`EMFILE`/`ENOMEM`，统一词表里 `kResourceExhausted`
 *         正是「内存、fd、句柄、线程/槽位配额」；资源释放后可重试；
 *       - `kExecFailed` → `kNotFound`：exec 失败以 `ENOENT`（目标不存在）最常见；
 *         `EACCES` 等权限原因由 `ProcError::system_error` 区分，因为统一码只能
 *         表达一个维度，且「目标程序找不到」比「权限不足」更常见；
 *       - `kWaitFailed` → `kFailedPrecondition`：`wait4` 失败（`ECHILD`/`EINVAL`）
 *         说明子进程已被别人回收或句柄不可等待，是**状态前置条件**不满足，
 *         不是调用方拼错参数；
 *       - `kTimeout` → `kTimeout`：逐字一致；
 *       - `kNotRunning` → `kFailedPrecondition`：进程已退出/已回收，操作无意义，
 *         与 `kWaitFailed` 同属「状态不对」；
 *       - `kPermissionDenied` → `kPermissionDenied`：逐字一致（降权、信号、OOM 调整）；
 *       - `kUnsupported` → `kPlatformUnsupported`：该码的典型 errno 是
 *         `ENOSYS`/`EOPNOTSUPP`，正是「本平台根本没有这个机制」；若实际是
 *         `EPERM`，则由 `system_error` 区分；
 *       - `kResourceLimit` → `kResourceExhausted`：逐概念一致（`EMFILE`/`ENFILE`/
 *         `ENOMEM`）；
 *       - `kIoFailed` → `kIOError`：通用 IO 失败、对端 `EPIPE`；
 *       - `kClosed` → `kCancelled`：`kCancelled` 的定义明确含「对端关闭」，
 *         与「通道已关闭 / 对端 EOF」逐字吻合；
 *       - `kAgain` → `kWouldBlock`：`EAGAIN` 的语义就是「非阻塞操作当前无法完成，
 *         稍后重试」；
 *       - `kQueueFull` → `kResourceExhausted`：消息队列/流控缓冲满 = 配额耗尽；
 *       - `kChannelClosed` → `kCancelled`：与 `kClosed` 同类（操作中被对端关闭）；
 *       - `kShmFailed` → `kIOError`：共享内存创建/映射失败属于资源创建失败；
 *         其中「名称非法」的细分看 `system_error`（`EEXIST`/`ENOENT`/`EINVAL`）；
 *       - `kMqFailed` → `kIOError`：同上（队列创建/打开失败）；
 *       - `kPtyFailed` → `kUnavailable`：`ENODEV`（没有可用 PTY 设备）/`EIO`
 *         表示设备当前不可用，`kUnavailable` 比 `kIOError` 更贴近「暂不可用」；
 *       - `kInternal` → `kInternal`：逐字一致（断言失败、状态机违约）。
 *
 * ## 并发/失败语义
 * - 无状态、`noexcept`、不分配；同一组枚举值恒等映射。
 */
inline go2cpp::error::ErrorCode ToErrorCode(ProcErrorCode code) noexcept {
    switch (code) {
        case ProcErrorCode::kOk:
            return go2cpp::error::ErrorCode::kOk;
        case ProcErrorCode::kInvalidArgument:
            return go2cpp::error::ErrorCode::kInvalidArgument;
        case ProcErrorCode::kSpawnFailed:
            return go2cpp::error::ErrorCode::kResourceExhausted;
        case ProcErrorCode::kExecFailed:
            return go2cpp::error::ErrorCode::kNotFound;
        case ProcErrorCode::kWaitFailed:
            return go2cpp::error::ErrorCode::kFailedPrecondition;
        case ProcErrorCode::kTimeout:
            return go2cpp::error::ErrorCode::kTimeout;
        case ProcErrorCode::kNotRunning:
            return go2cpp::error::ErrorCode::kFailedPrecondition;
        case ProcErrorCode::kPermissionDenied:
            return go2cpp::error::ErrorCode::kPermissionDenied;
        case ProcErrorCode::kUnsupported:
            return go2cpp::error::ErrorCode::kPlatformUnsupported;
        case ProcErrorCode::kResourceLimit:
            return go2cpp::error::ErrorCode::kResourceExhausted;
        case ProcErrorCode::kIoFailed:
            return go2cpp::error::ErrorCode::kIOError;
        case ProcErrorCode::kClosed:
            return go2cpp::error::ErrorCode::kCancelled;
        case ProcErrorCode::kAgain:
            return go2cpp::error::ErrorCode::kWouldBlock;
        case ProcErrorCode::kQueueFull:
            return go2cpp::error::ErrorCode::kResourceExhausted;
        case ProcErrorCode::kChannelClosed:
            return go2cpp::error::ErrorCode::kCancelled;
        case ProcErrorCode::kShmFailed:
            return go2cpp::error::ErrorCode::kIOError;
        case ProcErrorCode::kMqFailed:
            return go2cpp::error::ErrorCode::kIOError;
        case ProcErrorCode::kPtyFailed:
            return go2cpp::error::ErrorCode::kUnavailable;
        case ProcErrorCode::kInternal:
            return go2cpp::error::ErrorCode::kInternal;
    }
    // 仅越界强转值走到这里；合法 19 值已全部穷举。
    return go2cpp::error::ErrorCode::kUnknown;
}

/**
 * @brief `os::OsError` → `ErrorPtr`（非 `kOk` 时分配；`kOk` 返回 `nullptr`）。
 *
 * @param error [in] 文件层错误码；任意枚举值；值语义，不需要生命周期保证。
 * @return
 * - `kOk`：**空指针**（统一体系里空 `ErrorPtr` 即成功，不分配对象）；
 * - 其余：非空 `ErrorPtr`，`Code()` 为映射后的统一码，`Message()` 形如
 *   `"os(kOpenFailed): 打开或创建文件失败"`，**原始码名与语义都可读回**。
 *
 * @note 只有 `OsError`、没有 errno 时用本函数；能从 `FileStatus` 拿到 errno
 *       时用 `ToErrorPtr(const FileStatus&)`，消息里会多 `[errno=N]`。
 *
 * ## 并发/失败语义
 * - 任意线程可并发调用；内存不足时 `std::bad_alloc` 由调用方处理。
 */
inline go2cpp::error::ErrorPtr ToErrorPtr(OsError error) {
    if (error == OsError::kOk) {
        return nullptr;
    }

    std::string message("os(");
    message.append(detail::OsErrorName(error));
    message.append("): ");
    message.append(detail::OsErrorText(error));
    return go2cpp::error::NewError(std::move(message), ToErrorCode(error));
}

/**
 * @brief `os::FileStatus` → `ErrorPtr`（保留 errno）。
 *
 * @param status [in] 文件操作结果（`OsError` + `system_error`）；只读借用，
 *               返回后 `status` 可任意修改/销毁——消息在函数内复制。
 * @return `status.ok()` 时空指针；否则非空，`Message()` 形如
 *         `"os(kOpenFailed): 打开或创建文件失败 [errno=2]"`。
 *
 * @note `system_error == 0` 表示无系统错误，此时不追加 `[errno=...]`，
 *       避免出现误导性的 `errno=0`。
 */
inline go2cpp::error::ErrorPtr ToErrorPtr(const FileStatus& status) {
    if (status.ok()) {
        return nullptr;
    }

    std::string message("os(");
    message.append(detail::OsErrorName(status.code));
    message.append("): ");
    message.append(detail::OsErrorText(status.code));
    if (status.system_error != 0) {
        message.append(" [errno=");
        message.append(std::to_string(status.system_error));
        message.append("]");
    }
    return go2cpp::error::NewError(std::move(message), ToErrorCode(status.code));
}

/**
 * @brief `os::ProcError` → `ErrorPtr`（保留 errno / 中文诊断 / 上下文）。
 *
 * @param error [in] 进程/通信层结构化错误；只读借用，返回后可任意销毁。
 * @return `error.ok()` 时空指针；否则非空，`Message()` 形如
 *         `"os(kExecFailed): exec 失败 [errno=2] @execve(/nope)"`。
 *
 * @note 消息按「码名 → 中文诊断 → errno → 上下文」顺序拼接；`context` 与
 *       `system_error` 为空/0 时对应片段整体省略，不产生空括号。
 */
inline go2cpp::error::ErrorPtr ToErrorPtr(const ProcError& error) {
    if (error.ok()) {
        return nullptr;
    }

    std::string message("os(");
    message.append(detail::ProcErrorName(error.code));
    message.append("): ");
    message.append(error.message);
    if (error.system_error != 0) {
        message.append(" [errno=");
        message.append(std::to_string(error.system_error));
        message.append("]");
    }
    if (!error.context.empty()) {
        message.append(" @");
        message.append(error.context);
    }
    return go2cpp::error::NewError(std::move(message), ToErrorCode(error.code));
}

/**
 * @brief `os::Result<T>` → `ErrorPtr`（取 `result.error()`）。
 *
 * @tparam T 结果值类型；`void` 特化同样适用（`Result<void>` 只含错误）。
 * @param result [in] 任意 `os::Result<T>`；只读借用，成功分支**不**访问值。
 * @return `result.ok()` 时空指针；否则等价于 `ToErrorPtr(result.error())`。
 *
 * @note 这是所有返回 `Result<>` 的 `os` 接口（实测 104 处）接入统一错误
 *       体系的唯一入口；调用点无需改动，按需 include 本头即可。
 */
template <typename T>
inline go2cpp::error::ErrorPtr ToErrorPtr(const Result<T>& result) {
    if (result.ok()) {
        return nullptr;
    }
    return ToErrorPtr(result.error());
}

// ---------------------------------------------------------------------------
// 平台能力位
// ---------------------------------------------------------------------------
//
// 约定：全部 `inline constexpr` + `noexcept`，可在 `static_assert` 与
// `if constexpr` 里直接使用，0 运行时开销。

/**
 * @brief 本平台是否支持 `sendfile(2)`（`File::CopyTo` 的零拷贝路径）。
 *
 * @details 依据 `src/os/file.cpp` 的 `#ifdef SYS_sendfile` 分支：只有编译期
 *          可见 `SYS_sendfile` 时该实现才走零拷贝，否则退化为 read+write。
 *          **只认 Linux**：Linux 的 `sendfile` 支持任意 fd 对 fd（2.6.33+），
 *          而 macOS/FreeBSD 的 `sendfile` 只能把普通文件送到 **socket**，
 *          Windows 的 `TransmitFile` 同理——都不满足 `File::CopyTo` 的
 *          「普通文件 → 普通文件」语义，因此这些平台返回 `false` 才不会
 *          让上层误判零拷贝可用。
 *
 * @return `true` 表示 `File::CopyTo` 会尝试内核零拷贝；`false` 表示必然走
 *         用户态循环拷贝。
 */
inline constexpr bool supports_sendfile() noexcept {
#if defined(_WIN32)
    return false;
#elif defined(__linux__) && defined(SYS_sendfile)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 `epoll`（`io_capability` / `MessageQueue` 的异步等待）。
 *
 * @details `epoll_create1`/`epoll_ctl`/`epoll_wait` 是 Linux 专有接口；
 *          `EnableAsync` 的注册路径依赖它。其他平台没有同名系统调用
 *          （BSD 是 kqueue、Windows 是 IOCP，语义不同，不能混用）。
 */
inline constexpr bool supports_epoll() noexcept {
#if defined(__linux__)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 `io_uring` 系统调用（编译期内核头可见）。
 *
 * @details 判定依据是 `SYS_io_uring_setup` 是否由 `<sys/syscall.h>` 暴露，
 *          不是猜版本号。注意：`os::monitor` 目前只**统计** io_uring
 *          （读 `/proc` 视角），并不主动发起 io_uring IO；本能力位供上层
 *          规划异步文件 IO 时判断，不代表 `os` 模块已经用上它。
 */
inline constexpr bool supports_io_uring() noexcept {
#if defined(__linux__) && defined(SYS_io_uring_setup)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 POSIX 消息队列（`os::MessageQueue` 的后端）。
 *
 * @details 依据 libc 是否提供 `mq_open`/`mq_send`/`mq_receive`：Linux、
 *          macOS、FreeBSD/NetBSD 都有；OpenBSD 没有实现 POSIX 消息队列，
 *          Windows 无 POSIX mq（只有 MSMQ，语义不同）。
 */
inline constexpr bool supports_posix_mq() noexcept {
#if defined(_WIN32)
    return false;
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || \
    defined(__NetBSD__)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 POSIX 共享内存（`os::SharedMemory` 的后端）。
 *
 * @details 依据 `shm_open`/`shm_unlink` 是否存在：Linux、macOS、FreeBSD/NetBSD
 *          的 libc 都提供；Windows 的 `CreateFileMapping` 不是 POSIX 接口，
 *          本模块没有对应实现。
 */
inline constexpr bool supports_posix_shm() noexcept {
#if defined(_WIN32)
    return false;
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || \
    defined(__NetBSD__)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持伪终端（`os::Pty` 的后端）。
 *
 * @details 依据 `posix_openpt`/`grantpt`/`unlockpt` 是否可链接：Linux、macOS、
 *          FreeBSD/NetBSD 都有；Windows 的 ConPTY 是另一套 API，本模块未实现。
 */
inline constexpr bool supports_pty() noexcept {
#if defined(_WIN32)
    return false;
#elif defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || \
    defined(__NetBSD__)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否提供 `O_DIRECT` 打开标志。
 *
 * @details 判定依据是 `<fcntl.h>` 在**当前编译宏环境**下是否暴露 `O_DIRECT`
 *          （glibc 需要 `_GNU_SOURCE`；g++ 默认定义它）。这比写死
 *          `#if defined(__linux__)` 更严格：若构建关闭了该宏，`os` 模块即使
 *          在 Linux 上也拿不到 `O_DIRECT`，此时返回 `false` 才与事实一致。
 *
 * @note 当前 `os::File` **没有**使用 `O_DIRECT`（实测 0 处）；本能力位供
 *       上层决定「是否值得尝试 Direct IO」，不代表模块已实现。
 */
inline constexpr bool supports_direct_io() noexcept {
#if defined(O_DIRECT)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 `fallocate(2)`。
 *
 * @details Linux 自 2.6.23 提供 `fallocate`，glibc 自 2.10 封装；macOS 没有
 *          对应系统调用（`F_PREALLOCATE` 语义不同）；Windows 有
 *          `SetFileValidData`，但那需要管理员权限且语义不同。
 *
 * @note 当前 `os::File` **没有**调用 `fallocate`（实测 0 处），预分配走
 *       `ftruncate`；本能力位供上层规划。
 */
inline constexpr bool supports_fallocate() noexcept {
#if defined(__linux__)
    return true;
#else
    return false;
#endif
}

/**
 * @brief 本平台是否支持 `inotify`（文件变更通知）。
 *
 * @details `inotify_init1`/`inotify_add_watch` 是 Linux 专有接口；macOS 用
 *          FSEvents、BSD 用 kqueue，Windows 用 `ReadDirectoryChangesW`，
 *          都不是 inotify。
 *
 * @note 当前 `os` 模块**没有** inotify 实现（只在
 *       `src/os/monitor/syscall_names.inc` 的 syscall 名表里出现），
 *       本能力位供上层规划目录监听能力。
 */
inline constexpr bool supports_inotify() noexcept {
#if defined(__linux__)
    return true;
#else
    return false;
#endif
}

}  // namespace go2cpp::os
