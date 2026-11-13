/**
 * @file socket_option.hpp
 * @brief 跨平台 socket 选项——`SO_REUSEADDR` 的**语义反转**封装。
 *
 * ## 为什么必须封装（调查表 N1 风险）
 * | 平台 | `SO_REUSEADDR` 语义 |
 * |---|---|
 * | **Linux** | 只允许绑 `TIME_WAIT` 状态的端口——**安全**（防止误绑活跃连接） |
 * | **Windows** | 允许绑**已被其他 socket 占用**的端口——**危险**（两个进程能绑同一端口，流量随机分发） |
 *
 * 更糟的是：Windows 上 `SO_REUSEADDR` 会让**攻击者抢先绑定**你的端口（端口劫持）。
 *
 * ## 正确做法
 * - **Linux**：`SO_REUSEADDR`（复用 `TIME_WAIT`，重启服务不失败）；
 * - **Windows**：`SO_EXCLUSIVEADDRUSE`（**独占**，别人绑不上）。
 *
 * ## 为什么 Windows 分支**不**设 `SO_LINGER{1,0}`（重要，别再改回去）
 * 旧实现为了「跳过 `TIME_WAIT`」在监听 socket 上设 `SO_LINGER{1,0}`，这是错的：
 * 1. **监听 socket 的选项会被每条 accepted 连接继承**（Windows 10/11 实测
 *    `accepted.getsockopt(SO_LINGER).l_onoff == 1`；Linux 亦然）。于是所有连接
 *    正常 `close()` 都变成 RST：发送缓冲区中未发出的数据被丢弃，对端 `recv`
 *    得到 `ECONNRESET` 而非 EOF。日志/HTTP 的优雅关闭因此失效。
 * 2. **它对重启没有帮助**：监听 socket 关闭本身不产生 `TIME_WAIT`；实测在
 *    `SO_EXCLUSIVEADDRUSE` 下，即使存在服务端 `TIME_WAIT` 连接，同一端口也能
 *    立即重新 `bind`（场景：server 主动 close accepted conn 后立刻 rebind）。
 *
 * 需要在关闭时不进 `TIME_WAIT` 的调用方，应在**连接层**对每条已接受的
 * socket 显式设 `SO_LINGER{1,0}`——并明确接受「RST 丢弃未发数据」的代价。
 * 这不是平台层的默认行为。
 *
 * 详见 `docs/reports/cross-platform-syscall-audit.md`（TOP9: SO_REUSEADDR 语义反转）。
 *
 * ## 错误形态（Loose API 示范模块）
 * 监听 socket 的选项设置失败经常被调用方忽略（`(void)SetReuseAddr(fd)`），
 * 因此本接口按 `docs/modules/loose-api.md` 提供严格/宽松两种调用形态：
 * 传 `&err` 拿公共 `ErrorCode`；省略 `err` 或传 `nullptr` 表示 best-effort。
 */
#pragma once

#include "go2cpp/error/error.hpp"
#include "go2cpp/platform/net_types.hpp"  // SocketHandle（Windows 64 位 SOCKET）

#include <cstddef>

namespace go2cpp::platform {

/**
 * @brief 给监听 socket 设置「可重启」语义（跨平台正确版本）。
 *
 * @param fd  [in] socket 描述符（Linux fd / Windows `SOCKET` 转 int）。
 *            借用，不接管所有权；调用方保证在 `bind()` 之前调用。
 * @param err [out] 失败原因出口；**可为 `nullptr`（宽松用法，见下）**。
 *            严格用法传 `&err`：失败时写入非空 `go2cpp::error::ErrorPtr`
 *            （`Code()` 已按 errno / `WSAGetLastError` 映射），成功时置空。
 *            宽松用法传 `nullptr`：失败时**不构造错误对象**，只返回 `false`。
 * @return
 * - `true`：选项已设置——调用方可以继续 `bind()`；
 * - `false`：设置失败——严格用法下 `err` 非空，调用方**必须**检查 `Code()`
 *   （例如 `kInvalidArgument` = fd 不是 socket）。
 *
 * ## ⚠️ Loose API
 * **传 `nullptr` 会吞掉错误**——失败时只返回 `false`，且**不产生任何诊断**
 * （不构造错误对象、不格式化系统错误文本；连 errno 都可能已被覆盖）。
 * 现有 `(void)SetReuseAddr(fd)` 这类调用点属于**允许的 best-effort 场景**
 * （端口复用只为快速重启，失败不影响功能正确性）；**不要**在请求处理
 * 路径里用它。
 *
 * ## 语义
 * - Linux：`SO_REUSEADDR = 1`；
 * - Windows：仅 `SO_EXCLUSIVEADDRUSE = 1`；**不设** `SO_LINGER`（原因见上，
 *   监听 socket 上的 LINGER 会污染所有 accepted 连接）。
 *
 * ## 边界
 * - **必须在 `bind()` 之前调用**（两个平台都要求）；
 * - Windows 的 `SO_EXCLUSIVEADDRUSE` **不能与 `SO_REUSEADDR` 同时设**（会 `WSAEINVAL`）。
 *
 * @note 实现见 `src/platform/socket_option.cpp`：严格/宽松共用旧 `int* error`
 *       核心，`err == nullptr` 时跳过错误构造，不复制平台分支。
 */
// TODO(loose-api): 本接口属宽松 API，纳入《Loose API 清单》。
bool SetReuseAddr(SocketHandle fd, error::ErrorPtr* err = nullptr);

#if defined(_WIN32)
/// @brief `int` 形态的向后兼容转发（**仅 Windows**）。
///
/// @param fd [in] 32 位文件描述符。Windows 的 SOCKET 是 64 位，经 int 传入会
///           截断成错误句柄，所以这里只作为老调用方的兼容垫片；新代码请直接
///           用 `SocketHandle` 重载。
///
/// @note POSIX 上 `SocketHandle == int`，不需要转发（会与主重载重复定义）。
inline bool SetReuseAddr(int fd, error::ErrorPtr* err = nullptr) {
    return SetReuseAddr(static_cast<SocketHandle>(fd), err);
}
#endif

/**
 * @brief 显式传 `nullptr` 的宽松入口；与省略 `err` 完全等价。
 * @param fd [in] socket 描述符。借用，不接管所有权。
 * @return 成功 `true`；失败 `false`（**不产生诊断**）。
 * @note 只为消除 `nullptr` 在 `ErrorPtr*` / 旧 `int*` 之间的重载歧义。
 */
inline bool SetReuseAddr(SocketHandle fd, std::nullptr_t) {
    return SetReuseAddr(fd, static_cast<error::ErrorPtr*>(nullptr));
}

#if defined(_WIN32)
/// @brief 设置/写入 ReuseAddr。
inline bool SetReuseAddr(int fd, std::nullptr_t) {
    return SetReuseAddr(static_cast<SocketHandle>(fd),
                        static_cast<error::ErrorPtr*>(nullptr));
}
#endif

/**
 * @brief 旧 errno 形态（**保留**，已有调用方）：失败写平台错误码。
 *
 * @param fd    [in] socket 描述符。借用，不接管所有权。
 * @param error [out] 失败时写错误码（Linux `errno` / Windows `WSAGetLastError`）；
 *              成功时保持原值。可传 `nullptr` 表示不写错误码。**默认值已移除**：
 *              2 参调用现在由 `ErrorPtr` 宽松入口承接。
 * @return `true`=设置成功；`false`=失败（`error` 已写，若非空）。
 *
 * @note 新代码请用 `ErrorPtr` 形态（可拿到公共 `ErrorCode`）。
 */
bool SetReuseAddr(SocketHandle fd, int* error);

#if defined(_WIN32)
/// @brief `int` 形态的向后兼容转发（见上；**仅 Windows**）。
inline bool SetReuseAddr(int fd, int* error) {
    return SetReuseAddr(static_cast<SocketHandle>(fd), error);
}
#endif

}  // namespace go2cpp::platform
