#pragma once

/**
 * @file net.hpp
 * @brief 隧道模块的最小 TCP 层 + `relay::Stream` 适配器。
 *
 * @details 公网穿透要做成**可独立部署的两个可执行程序**（`tunnel-server` 跑在
 *          公网 VPS、`tunnel-client` 跑在 NAT 后），因此这里刻意只用
 *          POSIX socket + `poll(2)`，**不链接 `go2cpp_network`**：
 *
 *          - `go2cpp::net::Socket` 的等待路径与 IOManager / Fiber / hook 耦合，
 *            放进独立守护进程会连带运行时初始化与 `LD_PRELOAD` 语义；
 *          - RelayPipe 对 `Stream::Close()` 的要求是「**任意线程**调用后必须
 *            尽快打断阻塞中的 `Read`/`Write`」，这里用 `shutdown(2)` 直接满足，
 *            不依赖 Fiber 取消代际。
 *
 *          与 `src/p2p/` 的取舍一致：独立工具零运行时依赖，行为可预测。
 *
 * ## 关闭语义（RelayPipe 的硬契约）
 *
 * - `TcpConn::Shutdown()` 幂等、可在任意线程调用；内部只做 `shutdown(SHUT_RDWR)`
 *   并置关闭标记，**不 `close(fd)`**——fd 由析构函数在最后释放，避免「关闭后
 *   fd 被复用、读线程仍握着旧 fd」的 ABA 竞态。
 * - 阻塞在 `poll` 的读线程会被 `shutdown` 唤醒（返回 `POLLHUP`，`recv` 得 0）。
 * - 析构前调用方必须保证已没有线程在使用该 `TcpConn`（RelayPipe 返回即满足）。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/platform/net_types.hpp"  // SocketHandle / ToNative
#include "go2cpp/relay/relay_pipe.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

/// 全局作用域前置声明：`WriteV` 的入参类型。POSIX 下由 <sys/uio.h> 定义；
/// 头文件不直接包含它，避免影响非 POSIX 环境的头文件解析。
struct iovec;

namespace go2cpp {
namespace tunnel {

/// 一次读操作的分类结果。
struct IoResult {
    std::size_t count = 0;  ///< 读到的字节数（`eof` 时为 0）。
    int error = 0;          ///< errno；0 表示成功（含 `eof`）。
    bool eof = false;       ///< 对端已关闭（FIN 或 RST）。

    /// @brief 返回本次操作是否成功。
    bool ok() const noexcept { return error == 0 && !eof; }
};

/**
 * @brief 一条已建立的 TCP 连接（非阻塞 fd + `poll` 等待）。
 *
 * @details 线程模型：`Read` / `WriteAll` / `Shutdown` 可由不同线程并发调用；
 *          写侧用互斥量串行化，保证每次 `WriteAll` 的字节不交错。
 */
class TcpConn final {
public:
    using Ptr = std::shared_ptr<TcpConn>;

    /**
     * @brief 主动连接 `host:port`。
     * @param host 主机名或点分 IP。
     * @param port 端口。
     * @param timeout_ms 连接超时（毫秒）。
     * @param err 失败原因（可为空）。
     * @return 成功返回连接对象；失败返回空指针。
     */
    static Ptr Dial(const std::string& host, std::uint16_t port, int timeout_ms,
                    std::string* err);

    /// 从已 accept 的句柄接管（设置非阻塞 / TCP_NODELAY / KEEPALIVE）。
    /// @param fd [in] 平台 socket 句柄（Windows 是 64 位 `SOCKET`，**不能**用
    ///        `int` 中转：高 32 位会被截断，句柄永久失效）。无效值返回空指针。
    static Ptr FromFd(SocketHandle fd);

    ~TcpConn();

    TcpConn(const TcpConn&) = delete;
    TcpConn& operator=(const TcpConn&) = delete;

    /**
     * @brief 读一段数据。
     * @param data 目标缓冲。
     * @param length 最多读多少字节。
     * @param timeout_ms 最多等多久（毫秒）；`<0` 表示无限等（收盘时由
     *        `Shutdown()` 打断）。
     * @return `ok()` 为真表示读到字节；`eof` 为真表示对端关闭；
     *         否则 `error` 为 errno（`ETIMEDOUT` 超时、`ECANCELED` 已关闭）。
     */
    IoResult Read(void* data, std::size_t length, int timeout_ms);

    /**
     * @brief 写满 `length` 字节。
     * @param data 数据首地址。
     * @param length 字节数。
     * @param timeout_ms 单次写等待上限（毫秒），整体也受它约束。
     * @param err 失败原因（可为空）。
     * @return 全部写完返回 true。
     */
    bool WriteAll(const void* data, std::size_t length, int timeout_ms = 30000,
                  std::string* err = nullptr);

    /**
     * @brief 用一次 `writev(2)` 写出一组 iovec（合并写）。
     *
     * @param iov [in] 分段数组，每段 `{基址, 字节数}`；基址只在调用期间被读取。
     *            段数上限 64（超出返回 false，不静默截断）。
     * @param count [in] 段数；0 表示无数据、直接成功；负数非法。
     * @param timeout_ms [in] 整体写等待上限（毫秒）；0 表示立即超时。
     * @param err [out] 失败原因；成功时保持原值。
     * @return 全部字节写完返回 true；连接关闭 / 超时 / 段数过多返回 false，
     *         此时**可能已有部分字节上线**，调用方必须按「连接不可用」处理。
     *
     * ## 定位
     * 隧道控制连接上唯一的批量提交点：把「帧头 + 载荷」的多个分段合成一次
     * syscall，省掉每帧一次 `send`。写侧与 `WriteAll` 共用同一把互斥量，
     * 因此两者混用时帧不会交错；实现错了会导致帧边界错位、对端解码失败。
     *
     * ## 并发/失败语义
     * - 调用约束：任意线程，可与其他 `WriteAll` 并发（内部串行化）。
     * - 原子性：iovec 前缀按「字节流」推进，不保证一次 syscall 写完。
     * - 失败语义：不抛异常；失败后 `m_closed` 可能仍为 false，调用方须断开连接。
     */
    bool WriteV(const struct iovec* iov, int count, int timeout_ms = 30000,
                std::string* err = nullptr);

    /// 关闭读/写方向（幂等、可跨线程）；不释放 fd。
    void Shutdown() noexcept;

    /**
     * @brief 只关闭**写**方向（`shutdown(fd, SHUT_WR)`），读方向继续可用。
     *
     * @details TCP 半关闭：对端会读到 EOF，但本端仍能把对端发来的数据读完。
     *          这是 `RelayBytes` 在「一个方向先 EOF」时唯一正确的动作——全关
     *          会把反方向的在途数据砍断（HTTP 响应被截断、下载变短）。
     *
     * @note 幂等、可跨线程；不置 `m_closed`（那是全关标记），但会让后续
     *       `WriteAll` / `WriteV` 直接失败。不释放 fd。
     */
    void ShutdownWrite() noexcept;

    /// 是否已调用过 `Shutdown()`（或对端关闭导致内部标记）。
    bool closed() const noexcept { return m_closed.load(std::memory_order_acquire); }

    /// 写方向是否已关闭（`Shutdown()` 或 `ShutdownWrite()`）。
    bool write_closed() const noexcept {
        return m_closed.load(std::memory_order_acquire) ||
               m_write_closed.load(std::memory_order_acquire);
    }

    /// 底层 socket 句柄（诊断 / 传给 `splice` 等平台 API）。
    /// @return Windows 上是 64 位 `SOCKET`；需要 `int` 的旧接口必须显式转换，
    ///         且只在 POSIX（fd 本身就是 int）上可安全转换。
    SocketHandle handle() const noexcept { return m_fd; }

    /// 底层 fd（仅诊断；关闭后不可再用；无效时返回 -1）。
    /// @note 返回类型是 `int`（`relay::Stream::NativeFd()` 的契约）。Windows 上
    ///       这只是低 32 位——**不要**把它回传给 `FromFd()`，用 `handle()`。
    int fd() const noexcept { return static_cast<int>(ToNative(m_fd)); }

    /// 对端地址文本 `ip:port`；取不到时返回空串。
    std::string PeerText() const;

    /// 本端地址文本 `ip:port`。
    std::string LocalText() const;

    /**
     * @brief 等待 fd 就绪（`poll(2)` 封装，供监听器复用）。
     * @param fd [in] socket 句柄；**调用方保证有效**（内部经 `ToNative` 转换）。
     * @param events `POLLIN` / `POLLOUT`。
     * @param timeout_ms 超时；负数表示无限（EINTR 会重试）。
     * @return 0 就绪；`ETIMEDOUT` 超时；其它 errno 失败。
     */
    static int PollFd(SocketHandle fd, short events, int timeout_ms);

private:
    explicit TcpConn(SocketHandle fd) : m_fd(fd) {}

    SocketHandle m_fd = kInvalidSocket;
    std::atomic<bool> m_closed{false};
    /// 写方向已半关闭（`ShutdownWrite()`）；与 `m_closed` 分开，读方向仍可用。
    std::atomic<bool> m_write_closed{false};
    std::mutex m_write_mutex;
};

/**
 * @brief 用户态双向字节中继：`splice(2)` 不可用时的通用回退。
 *
 * @details 语义与 `relay::SplicePipe` **逐条对齐**（跨平台一致性是硬要求）：
 *          1. 每方向一条线程（单线程无法同时等两个 fd 的读就绪）；
 *          2. 读到 EOF 只对**目的端**做写方向半关闭（`ShutdownWrite`），反方向
 *             继续传输到它自己 EOF——绝不因为一个方向结束就砍断另一个方向；
 *          3. 空闲不是失败：按 1 秒分片等待，直到数据、EOF 或外部 `Shutdown()`
 *             打断（HTTP keep-alive、SSE、慢响应都会长时间无数据）；
 *          4. 只有读/写**失败**（含写超时 30 s）才 `Shutdown` 两端，让反方向
 *             立刻返回。
 *
 * @param a [in,out] 一端 TCP 连接；本函数双向转发，不拥有它。
 * @param b [in,out] 另一端；同样双向转发。
 * @param err [out] 可选；失败时写入首个错误文本；成功时保持原值。
 * @return 两个方向都干净 EOF 返回 true；任一方向读/写失败返回 false
 *         （此时两端已被 `Shutdown`，调用方仍应各自 `Shutdown()` 收尾）。
 *
 * ## 定位
 * Windows 数据面的唯一实现（Windows 没有 `splice`）。这里任何语义偏差都会
 * 让「同一 HTTP 服务在 Linux 正常、在 Windows 断流」，因此不能按「反正只是
 * 回退」降低要求。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程调用一次即可；本函数内部起一条辅助线程并 join 后返回；
 * - 原子性：同一方向内字节顺序严格保序；两方向独立；
 * - 失败语义：不抛异常；返回后两端可能仍可读（半关闭），调用方负责最终关闭；
 * - 不变量：返回 true 时两个方向都已收到 EOF，且已把 EOF 传播为对端的
 *   `SHUT_WR`。
 *
 * @note 早先版本用 30 秒单次读超时、且任一方向结束就 `Shutdown` 两端。后果是
 *       Windows 上「请求已发完、本地服务 30 秒后才响应」的连接被静默断开，
 *       而 Linux 零拷贝路径不受影响——属于跨平台语义缺陷，已按上文修掉。
 */
/// @param idle_timeout_ms 空闲超时（毫秒）：累计无数据超过该值即按失败关闭，
///        防止半开连接永久占用线程与 fd；`<=0` 表示不启用（旧行为）。
bool RelayBytes(TcpConn& a, TcpConn& b, std::string* err = nullptr,
                int idle_timeout_ms = 0);

/**
 * @brief TCP 监听器。
 *
 * @details `Accept()` 带超时，返回空表示「本次没有新连接」（超时或错误）；
 *          `Close()` 幂等，会打断阻塞中的 `Accept()`。
 */
class TcpListener final {
public:
    using Ptr = std::shared_ptr<TcpListener>;

    /**
     * @brief 绑定并监听。
     * @param host 监听地址，`0.0.0.0` 表示所有 IPv4 地址。
     * @param port 端口；`0` 表示由内核分配（可用 `BoundPort()` 查询）。
     * @param err 失败原因（可为空）。
     * @param backlog 已完成队列上限。
     * @return 监听器；失败返回空指针。
     */
    static Ptr Listen(const std::string& host, std::uint16_t port,
                      std::string* err, int backlog = 512);

    ~TcpListener();

    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    /// 接受一条连接；超时/关闭返回空。
    TcpConn::Ptr Accept(int timeout_ms);

    /// 关闭监听 fd（幂等、可跨线程）。
    void Close() noexcept;

    /// 实际绑定端口（`port` 传 0 时用于回读内核分配的端口）。
    std::uint16_t BoundPort() const noexcept { return m_port; }

    /// @brief 返回是否有效。
    bool valid() const noexcept { return IsValidSocket(m_fd); }

private:
    TcpListener(SocketHandle fd, std::uint16_t port)
        : m_fd(fd), m_port(port) {}
    SocketHandle m_fd = kInvalidSocket;
    std::uint16_t m_port = 0;
    std::atomic<bool> m_closed{false};
};

// ============================================================================
// relay::Stream 适配器
// ============================================================================

/**
 * @brief 把 `TcpConn` 适配成 `relay::Stream`。
 *
 * @details `Read` 在内部按 `read_timeout_ms` 分片等待：超时不算失败，继续等，
 *          直到读到数据、对端关闭或 `Close()` 被调用。这样 RelayPipe 的写
 *          deadline 判定不会被无数据的空闲期误触发（HTTP keep-alive 常见）。
 */
class SocketStream final : public relay::Stream {
public:
    using Ptr = std::shared_ptr<SocketStream>;

    /**
     * @param conn 底层连接（不转移所有权，调用方保证存活）。
     * @param read_timeout_ms 单次等待分片（毫秒），默认 1000。
     */
    explicit SocketStream(TcpConn::Ptr conn, int read_timeout_ms = 1000);

    /// @brief 读取。
    streams::ReadResult Read(char* data, std::size_t size) override;
    /// @brief 写入。
    streams::WriteResult Write(const char* data, std::size_t size) override;
    /// @brief 关闭连接/资源。
    ErrorPtr Close() override;

    /// @brief 返回连接。
    const TcpConn::Ptr& conn() const noexcept { return m_conn; }

    /// 底层 socket fd；无连接时 -1（供 relay::SplicePipe 零拷贝转发）。
    int NativeFd() const noexcept override;

private:
    TcpConn::Ptr m_conn;
    int m_read_timeout_ms;
};

/**
 * @brief 带「预读字节」的流包装。
 *
 * @details 服务端为了按 `Host` / 路径路由，必须先读掉 HTTP 请求头；这次
 *          `recv` 很可能把请求体也一起读进来。这些字节不能丢，因此先把它们
 *          吐给隧道，再回落到真实连接。
 */
class PrefixedStream final : public relay::Stream {
public:
    /**
     * @param inner 底层流（不转移所有权）。
     * @param prefix 已经读到的字节。
     */
    PrefixedStream(relay::Stream* inner, std::string prefix);

    /// @brief 读取。
    streams::ReadResult Read(char* data, std::size_t size) override;
    /// @brief 写入。
    streams::WriteResult Write(const char* data, std::size_t size) override;
    /// @brief 关闭连接/资源。
    ErrorPtr Close() override;

private:
    relay::Stream* m_inner;
    std::string m_prefix;
    std::size_t m_offset = 0;
};

/**
 * @brief 在一端读到 EOF 时关闭**另一条**流的包装器。
 *
 * @details RelayPipe 的正常 EOF 语义是「不关闭任何端点」（半关闭由调用方决定）。
 *          HTTP 场景需要的是全关闭：浏览器一关连接，隧道流就必须关，否则
 *          客户端另一方向永远等不到数据、RelayPipe 永远不返回。本包装器把
 *          「读到 EOF」翻译成「关闭对端 Stream」，从而让两条方向都能收尾。
 */
class EofClosingStream final : public relay::Stream {
public:
    /**
     * @param inner 本方向读取的流（不转移所有权）。
     * @param peer 读到 EOF 时要关闭的流（不转移所有权）。
     */
    EofClosingStream(relay::Stream* inner, relay::Stream* peer);

    /// @brief 读取。
    streams::ReadResult Read(char* data, std::size_t size) override;
    /// @brief 写入。
    streams::WriteResult Write(const char* data, std::size_t size) override;
    /// @brief 关闭连接/资源。
    ErrorPtr Close() override;

private:
    relay::Stream* m_inner;
    relay::Stream* m_peer;
};

}  // namespace tunnel
}  // namespace go2cpp
