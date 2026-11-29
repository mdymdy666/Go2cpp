/**
 * @file platform_ops.hpp
 * @brief 平台**抽象表**：把 70 处 `#if defined(_WIN32)` 收敛为一张函数指针表。
 *
 * ## 为什么是函数指针表，而不是虚函数/模板策略
 * 1. **零间接开销可选**：`GetPlatformOps()` 返回 `inline const` 表的引用，
 *    调用 `ops.close_socket(fd)` 在 `-O2` 下就是一次直接调用（表项在编译期
 *    已知），不像虚函数那样阻止内联；热路径仍可继续直接调用同名 inline 函数。
 * 2. **可审计**：表是「平台必须提供哪些操作」的清单，缺一项链接期/编译期即
 *    报错（结构体字段未填）。新增平台 = 填一张表，不改调用点。
 * 3. **可测试**：测试可以拿 `GetPlatformOps()` 的每一项与直接调用对比，
 *    验证「表项 == 真实实现」，避免表与实现漂移（本项目已有 `Send` 双实现
 *    漂移的先例，D9/D10）。
 *
 * ## 边界（不做什么）
 * - **不**把全部 API 塞进表：只收「实现确有平台差异」且签名可统一的 11 项；
 *   `Accept`/`SendTo`/`RecvFrom` 的 `sockaddr` 系列签名差异大，留在原头。
 * - **不**做运行时替换（没有 setter）：替换会引入全局可变状态与原子读，
 *   破坏「POSIX 热路径 6 条指令」的结论；需要故障注入的测试直接调用底层函数。
 * - **不**改变现有 API 语义：表项都是既有 inline 函数的地址，行为完全一致。
 *
 * ## 与 libuv 的对照
 * libuv 用 `uv__nonblock(fd, set)` 单点吸收 `fcntl`/`ioctlsocket` 差异，但每个
 * 平台仍各自实现整个 `core.c`。本表采用「同一份 inline 实现 + 一张入口表」，
 * 差异仍在函数内部，但**入口集合**成为契约；这适合 Windows 不在 CI 的现状
 * （Rust std 式整模块复制会漂移，见 `docs/research/platform-industry.md` §3）。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */
#pragma once

#include "go2cpp/platform/socket_compat.hpp"

namespace go2cpp::platform {

/**
 * @brief 平台操作表：每项都对应 `socket_compat.hpp` 中一个跨平台入口。
 *
 * @note 全部字段非空；默认表由 `GetPlatformOps()` 在编译期选定。
 * @note 函数指针都带 `noexcept`，与底层 inline 函数签名一致。
 */
struct PlatformOps {
    /// 平台名（`"posix"` / `"windows"`），用于日志与测试。
    const char* name;

    /// @see CreateSocket
    SocketHandle (*create_socket)(int family, int type, int protocol) noexcept;

    /// @see CloseSocket
    void (*close_socket)(SocketHandle fd) noexcept;

    /// @see SetNonBlockingSocket
    bool (*set_nonblocking_socket)(SocketHandle fd) noexcept;

    /// @see SetBlockingSocket
    bool (*set_blocking_socket)(SocketHandle fd) noexcept;

    /// @see ShutdownSocket
    bool (*shutdown_socket)(SocketHandle fd, int how) noexcept;

    /// @see WaitSocket
    int (*wait_socket)(SocketHandle fd, short events, int timeout_ms) noexcept;

    /// @see SetSocketOptionInt
    bool (*set_socket_option_int)(SocketHandle fd, int level, int optname,
                                  int value) noexcept;

    /// @see GetSocketOptionInt
    bool (*get_socket_option_int)(SocketHandle fd, int level, int optname,
                                  int* value) noexcept;

    /// @see Send
    ssize_t (*send)(SocketHandle fd, const void* data, std::size_t length,
                    int flags) noexcept;

    /// @see Recv
    ssize_t (*recv)(SocketHandle fd, void* buffer, std::size_t length,
                    int flags) noexcept;
};

namespace detail {

/// @brief POSIX 表：所有入口指向 `socket_compat.hpp` 的 inline 实现。
inline const PlatformOps kPosixOps = {
    "posix",        CreateSocket,          CloseSocket,
    SetNonBlockingSocket, SetBlockingSocket, ShutdownSocket,
    WaitSocket,     SetSocketOptionInt,    GetSocketOptionInt,
    Send,           Recv,
};

/// @brief Windows 表：同一组入口，差异由各自 inline 函数的 `#if` 分支吸收。
inline const PlatformOps kWin32Ops = {
    "windows",      CreateSocket,          CloseSocket,
    SetNonBlockingSocket, SetBlockingSocket, ShutdownSocket,
    WaitSocket,     SetSocketOptionInt,    GetSocketOptionInt,
    Send,           Recv,
};

}  // namespace detail

/**
 * @brief 取当前平台的抽象表（编译期选择，返回静态存储期引用）。
 *
 * @return `const PlatformOps&`，生命周期贯穿进程；不可为空。
 * @note 返回值是 `inline const` 变量，跨 TU 取地址一致（C++17 inline 变量）。
 */
inline const PlatformOps& GetPlatformOps() noexcept {
#if defined(_WIN32)
    return detail::kWin32Ops;
#else
    return detail::kPosixOps;
#endif
}

}  // namespace go2cpp::platform
