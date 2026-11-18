#pragma once

/**
 * @file transport.hpp
 * @brief 传输抽象 + TCP 实现（Linux/POSIX 与 Windows Winsock 共用同一份代码）。
 *
 * @details
 * RPC 的 Server/Client 只依赖 `Transport` 的四个动作：写全部、读一段、关闭、
 * 拿句柄。这样同一套 RPC 语义可以跑在 TCP 上，也可以跑在 WebSocket 上
 * （见 `go2cpp/rpc/websocket_transport.hpp`）——后者把一条 WebSocket 二进制
 * 消息当作一段字节流，内部做重组。
 *
 * ## 为什么不用 `go2cpp::net::Socket`
 *
 * `net::Socket` 绑定 IOManager/Fiber 调度器，链接面是整个 runtime；RPC 的
 * 数据面只需要「阻塞 send/recv + 超时等待」，裸 syscall 的路径更短、依赖
 * 更小（`go2cpp_rpc` 只链 `go2cpp_frame` + `go2cpp_reflect`）。需要接入
 * 项目网络栈时，实现一个 `Transport` 适配器即可，不需要改 RPC 核心。
 *
 * ## 句柄类型（**不要改成 `int`**）
 *
 * 底层句柄一律是 `SocketHandle`（`net_types.hpp`：POSIX `int` / Windows 64 位
 * `SOCKET`）。Windows 的 `SOCKET` 是 `UINT_PTR`，塞进 `int` 会截断高 32 位，
 * 句柄永远无效——这是本项目踩过的坑（P0）。因此：
 * - `fd()` 返回 `SocketHandle` 而不是 `int`；POSIX 上二者同宽，源码兼容；
 * - 传给系统调用前必须 `ToNative()`；
 * - 有效性用 `IsValidSocket()`，不要写 `fd >= 0`（Windows 的 `INVALID_SOCKET`
 *   是无符号 `~0`，`>= 0` 恒真）。
 *
 * ## 延迟相关的默认设置
 *
 * - `TCP_NODELAY`：默认开启。小请求-响应在 Nagle + delayed ACK 下会出现
 *   40 ms 级停顿，这是 RPC 延迟最大的单点风险；
 * - `SO_REUSEADDR`：监听端开启，便于测试反复 bind 同一端口；
 * - 连接建立用非阻塞 connect + 就绪等待，超时可控；
 * - 读路径不做额外缓冲：`Read` 直接 recv 到调用方缓冲。
 *
 * ## 生命周期
 *
 * `TcpTransport::Close()` 只 `shutdown` 不 `close`：它负责唤醒阻塞中的读线程，
 * 真正的句柄释放在析构里做。这样「读线程退出 → Connection 析构 → close」
 * 的顺序不会让句柄在别的线程仍读时被复用。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "go2cpp/platform/net_types.hpp"  // SocketHandle / ToNative / IsValidSocket
#include "go2cpp/rpc/status.hpp"

namespace go2cpp::rpc {

/**
 * @brief 监听/连接地址。
 *
 * 支持 `":8080"`（监听任意地址 / 连接 127.0.0.1）、`"127.0.0.1:8080"`、
 * `"localhost:8080"`。IPv6 字面量（`[::1]:port`）暂不支持，解析返回 false。
 */
struct Endpoint {
    std::string host;     ///< 主机名或 IPv4 字面量；空表示任意/回环。
    std::uint16_t port = 0;  ///< 端口；0 表示由内核分配（仅监听端）。

    /// @brief 解析 `"host:port"`；失败返回 false。
    static bool Parse(std::string_view text, Endpoint* out);

    /// @brief 规范化文本（`"host:port"`，空 host 输出 `":port"`）。
    std::string ToString() const;
};

/**
 * @brief 字节流传输接口。
 *
 * @details 实现必须满足：
 * - `WriteAll` 要么写完全部字节，要么返回失败（不允许部分写入后返回成功）；
 * - `Read` 阻塞到至少 1 字节、EOF 或错误；返回 0 表示对端关闭；
 * - `Close` 可被其他线程调用以唤醒阻塞中的 `Read`/`WriteAll`，且幂等；
 * - `Close` 之后 `WriteAll` 必须快速失败（不阻塞）。
 */
class Transport {
   public:
    virtual ~Transport() = default;

    /**
     * @brief 写完全部字节。
     * @param data 数据首地址（`size == 0` 时可为 nullptr）。
     * @param size 字节数。
     * @param status 失败状态（可为 nullptr）。
     * @return 成功 true。
     */
    virtual bool WriteAll(const void* data, std::size_t size, Status* status) = 0;

    /**
     * @brief 读一段字节（阻塞）。
     * @param data 目标缓冲。
     * @param size 缓冲容量。
     * @param status 失败状态（可为 nullptr）。
     * @return 实际字节数；0 表示对端关闭；-1 表示错误。
     */
    virtual std::ptrdiff_t Read(void* data, std::size_t size, Status* status) = 0;

    /// @brief 唤醒并标记关闭（幂等）。
    virtual void Close() noexcept = 0;

    /**
     * @brief 底层 socket 句柄（诊断用；非 socket 实现返回 `kInvalidSocket`）。
     * @return `SocketHandle`；**不是** `int`——Windows 上 `int` 会截断 64 位句柄。
     */
    virtual SocketHandle fd() const noexcept { return kInvalidSocket; }

    /**
     * @brief 是否支持「就绪等待」（poll）——调用线程自读路径的前提。
     * @return true 表示 `WaitReadable` 可用；默认 false（如 WebSocket 适配器）。
     */
    virtual bool pollable() const noexcept { return false; }

    /**
     * @brief 等待可读（仅 `pollable()` 为真时有意义）。
     * @param timeout_ms [in] 超时毫秒；0 = 立即返回；<0 = 无限等待。
     * @return 1 = 可读；0 = 超时；-1 = 错误或该传输不支持。
     */
    virtual int WaitReadable(int timeout_ms) {
        (void)timeout_ms;
        return -1;
    }
};

/**
 * @brief TCP 传输（阻塞 socket + 就绪等待超时；Linux 与 Windows 同一份实现）。
 */
class TcpTransport final : public Transport {
   public:
    /**
     * @brief 建立到远端的连接。
     * @param endpoint 目标地址（host 为空时连 127.0.0.1）。
     * @param timeout 连接超时。
     * @param status 失败状态。
     * @param no_delay 是否设置 `TCP_NODELAY`（默认 true，RPC 小消息必须开）。
     * @return 成功返回对象；失败返回 nullptr。
     */
    static std::unique_ptr<TcpTransport> Connect(const Endpoint& endpoint,
                                                 std::chrono::milliseconds timeout,
                                                 Status* status, bool no_delay = true);

    /**
     * @brief 接管一个已连接的句柄（accept 之后）。
     * @param fd 已连接 socket；本类拥有它。
     * @param no_delay 是否设置 `TCP_NODELAY`（服务端 accept 路径恒为 true）。
     */
    explicit TcpTransport(SocketHandle fd, bool no_delay = true) noexcept;

    ~TcpTransport() override;
    TcpTransport(const TcpTransport&) = delete;
    TcpTransport& operator=(const TcpTransport&) = delete;

    /// @brief 设置/写入 All。
    bool WriteAll(const void* data, std::size_t size, Status* status) override;
    /// @brief 读取。
    std::ptrdiff_t Read(void* data, std::size_t size, Status* status) override;
    /// @brief 关闭连接/资源。
    void Close() noexcept override;
    /// @brief 返回持有的 fd。
    SocketHandle fd() const noexcept override { return m_fd; }
    /// @brief 返回是否可轮询。
    bool pollable() const noexcept override { return true; }
    /// @brief 等待。
    int WaitReadable(int timeout_ms) override;

    /// @brief 是否已关闭。
    bool closed() const noexcept { return m_closed.load(std::memory_order_acquire); }

   private:
    SocketHandle m_fd{kInvalidSocket};  ///< socket 句柄（内部存储）。
    std::atomic<bool> m_closed{false};     ///< 关闭标志（Close 后写路径快速失败）。
};

/**
 * @brief TCP 监听器。
 */
class TcpListener {
   public:
    /**
     * @brief 绑定并监听。
     * @param endpoint 地址（host 为空表示 0.0.0.0）。
     * @param backlog listen backlog。
     * @param status 失败状态。
     * @return 成功返回对象；失败返回 nullptr。
     */
    static std::unique_ptr<TcpListener> Bind(const Endpoint& endpoint, int backlog,
                                             Status* status);

    ~TcpListener();
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    /**
     * @brief 接受一个连接（最多等 `timeout_ms` 毫秒）。
     * @param timeout_ms 超时；< 0 表示无限等待。
     * @param status 失败状态；超时返回 nullptr 且 `status` 为 kOk。
     * @return 新连接；超时/关闭返回 nullptr。
     */
    std::unique_ptr<TcpTransport> Accept(int timeout_ms, Status* status);

    /// @brief 实际监听端口（`Bind` 传 0 时由内核分配）。
    std::uint16_t port() const noexcept { return m_port; }

    /// @brief 监听句柄（`SocketHandle`，不是 `int`）。
    SocketHandle fd() const noexcept { return m_fd; }

    /// @brief 是否有效。
    bool valid() const noexcept { return IsValidSocket(m_fd); }

    /// @brief 关闭监听（可从其他线程调用以唤醒 `Accept`）。
    void Close() noexcept;

   private:
    TcpListener(SocketHandle fd, std::uint16_t port) noexcept
        : m_fd(fd), m_port(port) {}
    SocketHandle m_fd{kInvalidSocket};  ///< 监听句柄（内部存储）。
    std::uint16_t m_port{0};             ///< 实际端口。
    std::atomic<bool> m_closed{false};   ///< 关闭标志。
};

/**
 * @brief 把**平台 socket 错误码**转成 `kUnavailable` 状态文本。
 *
 * @param action [in] 出错的动作名（`"connect"` / `"send"` …）；nullptr 按 `"socket"`。
 * @param error_number [in] 平台错误码：Linux 是 `errno`、Windows 是
 *        `WSAGetLastError()` 的返回值。**不要**先自己转：本函数内部经
 *        `WsaToErrno` 归一，再按 errno 语义取文本。
 * @return `kUnavailable` 状态；`message` 形如 `"connect: Connection refused"`，
 *         Windows 上额外带 `" (socket error 10061)"` 便于排查。
 */
Status SocketErrorStatus(const char* action, int error_number);

}  // namespace go2cpp::rpc
