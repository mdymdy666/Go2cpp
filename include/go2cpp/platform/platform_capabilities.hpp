/**
 * @file platform_capabilities.hpp
 * @brief 平台**能力位**集中声明：用编译期位掩码回答「本平台有没有这个机制」。
 *
 * ## 为什么需要
 * 此前能力缺口只写在注释与文档里（`file_io.hpp` 的「Windows 能力缺口」段、
 * `error_support.hpp` 的 `PlatformAbilityError` 说明），调用方要判断只能：
 * 1) 自己写 `#if defined(_WIN32)`（把平台差异扩散到业务层），或
 * 2) 试调用一次再看 `errno == ENOTSUP`（把能力查询变成运行时副作用）。
 * 两者都不可组合。本头把「有没有」变成 `constexpr` 查询，业务层可
 * `if constexpr (HasPlatformCapability(...))` 在编译期裁剪，且**不引入任何
 * 系统头**（只依赖 `<cstdint>`），可安全被全项目包含。
 *
 * ## 设计（参照 Boost.Asio `detail/config.hpp`、Rust `sys::pal`）
 * - 位掩码是**编译期常量**：非 Windows 平台全部置位；Windows 置位规则见下；
 * - 每一位对应一个**真实代码路径**，不是愿望：值必须与 `file_io.hpp` /
 *   `socket_compat.hpp` / `futex.hpp` 的实现一致，测试逐位断言；
 * - 语义差异（不是有无）单独用一位表达，例如 `kWakeEventAccumulates`：
 *   Linux `eventfd` 累积计数，Windows `CreateEvent` 只合并一次。
 *
 * ## Windows 置位规则（本轮的实测修正）
 * | 能力 | Windows | 依据 |
 * |---|---|---|
 * | `kFileNonBlocking` | **0** | `file_io.hpp:197` 恒 `ENOTSUP`，CRT 句柄无非阻塞语义 |
 * | `kFilePoll` | **0** | `file_io.hpp:272` 恒 `ENOTSUP`，`WSAPoll` 只收 `SOCKET` |
 * | `kVectorIo` | **0** | `net_types.hpp:328/334` `readv/writev` 返回 `ENOSYS` |
 * | `kFutex` | **1**（条件） | `futex.hpp` 用 `WaitOnAddress` 动态解析；Win7 运行时 `FutexAvailable()==false`，编译期仍算「有能力」 |
 * | `kNativeWakeHandle` | **1** | `WakeEvent::NativeHandle()` 返回 `HANDLE` |
 * | `kWakeEventAccumulates` | **0** | `CreateEventW` 二值信号，多次 `SetEvent` 只算一次 |
 * | 其余 socket/文件顺序 IO/截断/原子 rename/SIGPIPE 抑制 | **1** | 各自实现齐全 |
 *
 * @note 这是**编译期**能力，不代表运行时一定成功：`kFutex` 在 Win7 上会降级为
 *       自旋等待（`FutexSpinWait`），调用方仍应查 `FutexAvailable()`。
 * @note 新增平台（macOS 等）只需在下方加一个 `#elif` 分支并给出一张掩码，
 *       不需要改任何调用点——这是本头相对 70 处散落 `#if` 的核心收益。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */
#pragma once

#include <cstdint>

namespace go2cpp::platform {

/**
 * @brief 平台能力位。每一位对应一条**已实现**的代码路径。
 *
 * @note 枚举值不要重排：掩码会出现在测试与日志里，重排会让历史数据失真。
 */
enum class PlatformCapability : std::uint32_t {
    kSocketCreate = 1u << 0,          ///< `CreateSocket`（含 Winsock 惰性初始化）。
    kSocketNonBlocking = 1u << 1,     ///< `SetNonBlockingSocket` / `SetBlockingSocket`。
    kSocketPoll = 1u << 2,            ///< `WaitSocket`（POSIX `poll`；Windows `WSAPoll`）。
    kSocketShutdown = 1u << 3,        ///< `ShutdownSocket`。
    kSocketOption = 1u << 4,          ///< `Set/GetSocketOptionInt`。
    kFileSequentialIo = 1u << 5,      ///< `Read`/`Write`/`Pread`/`Pwrite` 顺序 IO。
    kFileNonBlocking = 1u << 6,       ///< 文件 fd 可设非阻塞（Windows 为 0）。
    kFilePoll = 1u << 7,              ///< 文件 fd 可被等待（Windows 为 0）。
    kFileTruncate = 1u << 8,          ///< `Truncate`（Windows 走 `_chsize_s`）。
    kFutex = 1u << 9,                 ///< 按地址等待/唤醒（Windows `WaitOnAddress`，条件可用）。
    kWakeEvent = 1u << 10,            ///< `WakeEvent` 可用。
    kNativeWakeHandle = 1u << 11,     ///< `WakeEvent::NativeHandle()` 可交给外部 poll/select。
    kWakeEventAccumulates = 1u << 12, ///< 多次 `Notify` 累积计数（仅 Linux `eventfd`）。
    kAtomicRename = 1u << 13,         ///< `AtomicRename` 原子替换。
    kVectorIo = 1u << 14,             ///< `readv`/`writev`（Windows 为 0）。
    kSigpipeSuppression = 1u << 15,   ///< 写已关闭连接不会终止进程（两平台均为 1，机制不同）。
};

/// @brief 取单个能力的位值（供日志/测试与掩码按位与）。
constexpr std::uint32_t CapabilityBit(PlatformCapability capability) noexcept {
    return static_cast<std::uint32_t>(capability);
}

/**
 * @brief 查询任意掩码是否包含某能力。
 * @param mask [in] 能力掩码（通常是 `kPlatformCapabilityMask`）。
 * @param capability [in] 待查能力。
 */
constexpr bool HasCapability(std::uint32_t mask,
                             PlatformCapability capability) noexcept {
    return (mask & CapabilityBit(capability)) != 0;
}

#if defined(_WIN32)
/// @brief 当前平台能力掩码（编译期常量，Windows）。
inline constexpr std::uint32_t kPlatformCapabilityMask =
    CapabilityBit(PlatformCapability::kSocketCreate) |
    CapabilityBit(PlatformCapability::kSocketNonBlocking) |
    CapabilityBit(PlatformCapability::kSocketPoll) |
    CapabilityBit(PlatformCapability::kSocketShutdown) |
    CapabilityBit(PlatformCapability::kSocketOption) |
    CapabilityBit(PlatformCapability::kFileSequentialIo) |
    // kFileNonBlocking / kFilePoll / kVectorIo / kWakeEventAccumulates: 无。
    CapabilityBit(PlatformCapability::kFileTruncate) |
    CapabilityBit(PlatformCapability::kFutex) |
    CapabilityBit(PlatformCapability::kWakeEvent) |
    CapabilityBit(PlatformCapability::kNativeWakeHandle) |
    CapabilityBit(PlatformCapability::kAtomicRename) |
    CapabilityBit(PlatformCapability::kSigpipeSuppression);
/// @brief 平台名（编译期常量）。
inline constexpr const char* kPlatformName = "windows";
#else
/// @brief 当前平台能力掩码（编译期常量，POSIX）。
inline constexpr std::uint32_t kPlatformCapabilityMask =
    CapabilityBit(PlatformCapability::kSocketCreate) |
    CapabilityBit(PlatformCapability::kSocketNonBlocking) |
    CapabilityBit(PlatformCapability::kSocketPoll) |
    CapabilityBit(PlatformCapability::kSocketShutdown) |
    CapabilityBit(PlatformCapability::kSocketOption) |
    CapabilityBit(PlatformCapability::kFileSequentialIo) |
    CapabilityBit(PlatformCapability::kFileNonBlocking) |
    CapabilityBit(PlatformCapability::kFilePoll) |
    CapabilityBit(PlatformCapability::kFileTruncate) |
    CapabilityBit(PlatformCapability::kFutex) |
    CapabilityBit(PlatformCapability::kWakeEvent) |
    CapabilityBit(PlatformCapability::kNativeWakeHandle) |
    CapabilityBit(PlatformCapability::kWakeEventAccumulates) |
    CapabilityBit(PlatformCapability::kAtomicRename) |
    CapabilityBit(PlatformCapability::kVectorIo) |
    CapabilityBit(PlatformCapability::kSigpipeSuppression);
/// @brief 平台名（编译期常量）。
inline constexpr const char* kPlatformName = "posix";
#endif

/// @brief 当前平台是否具备某能力（编译期可求值）。
constexpr bool HasPlatformCapability(PlatformCapability capability) noexcept {
    return HasCapability(kPlatformCapabilityMask, capability);
}

/**
 * @brief 能力名（用于日志与测试失败信息）。
 * @return 静态字符串；未知值返回 `"unknown"`。
 */
constexpr const char* PlatformCapabilityName(
    PlatformCapability capability) noexcept {
    switch (capability) {
        case PlatformCapability::kSocketCreate: return "socket_create";
        case PlatformCapability::kSocketNonBlocking: return "socket_nonblocking";
        case PlatformCapability::kSocketPoll: return "socket_poll";
        case PlatformCapability::kSocketShutdown: return "socket_shutdown";
        case PlatformCapability::kSocketOption: return "socket_option";
        case PlatformCapability::kFileSequentialIo: return "file_sequential_io";
        case PlatformCapability::kFileNonBlocking: return "file_nonblocking";
        case PlatformCapability::kFilePoll: return "file_poll";
        case PlatformCapability::kFileTruncate: return "file_truncate";
        case PlatformCapability::kFutex: return "futex";
        case PlatformCapability::kWakeEvent: return "wake_event";
        case PlatformCapability::kNativeWakeHandle: return "native_wake_handle";
        case PlatformCapability::kWakeEventAccumulates: return "wake_event_accumulates";
        case PlatformCapability::kAtomicRename: return "atomic_rename";
        case PlatformCapability::kVectorIo: return "vector_io";
        case PlatformCapability::kSigpipeSuppression: return "sigpipe_suppression";
    }
    return "unknown";
}

}  // namespace go2cpp::platform
