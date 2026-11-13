#pragma once

/**
 * @file socket.hpp
 * @brief TCP、UDP、Unix Socket 的 RAII 封装。
 * @details Socket 不拥有调度器；在受管 Fiber 中遇到 EAGAIN 会通过当前
 *          IOManager 让出 Fiber，在普通线程中使用 poll。Socket 对象拥有 fd，
 *          accept 返回新的拥有对象，底层 fd 可通过 release 转移。
 */

#include "go2cpp/network/address.hpp"
#include "go2cpp/context.hpp"
#include "go2cpp/io.hpp"
#include "go2cpp/core/parking_condition.hpp"

#include <chrono>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <string>
#include "go2cpp/platform/net_types.hpp"
#include <sys/types.h>

namespace go2cpp::net {

enum class SocketType { Tcp = SOCK_STREAM, Udp = SOCK_DGRAM, UnixStream = SOCK_STREAM,
                        UnixDatagram = SOCK_DGRAM };

/** @brief Socket 系统错误结果，error 为 errno 值，0 表示成功。 */
struct SocketResult {
    ssize_t transferred{-1};
    int error{0};
    /// @brief 返回本次 socket 传输是否成功（字节数非负且无错误）。
    bool ok() const noexcept { return transferred >= 0 && error == 0; }
};

/**
 * @brief 批量接收中的一个数据报槽位（recvmmsg 的每条消息）。
 * @details 调用方负责填 `data` / `capacity`，返回后读 `received` /
 *          `from` / `from_length`。每个槽位自带缓冲区，不复用同一块内存——
 *          批量收包不会因为共享缓冲区而互相覆盖。
 * @note 主要面向数据报套接字（UDP / Unix datagram）；流式套接字上一次
 *       recvmmsg 可能只填满前几个槽位，剩余数据仍留在内核。
 */
struct RecvBatchEntry {
    void* data{nullptr};      ///< 接收缓冲区首地址，必须非空。
    std::size_t capacity{0};  ///< 缓冲区容量，必须大于 0。
    std::size_t received{0};  ///< 实际收到的字节数（返回时写）。
    sockaddr_storage from{};  ///< 来源地址（返回时写）。
    socklen_t from_length{0}; ///< 来源地址实际长度（返回时写）。
};

/**
 * @brief 批量发送中的一个数据报（sendmmsg 的每条消息）。
 * @note `to` 为空表示使用已 connect 的对端地址；非空时用 `to`/`to_length`。
 */
struct SendBatchEntry {
    const void* data{nullptr};   ///< 数据首地址，必须非空。
    std::size_t length{0};       ///< 数据长度（UDP 允许 0，表示空数据报）。
    const sockaddr* to{nullptr}; ///< 目标地址；为空表示已连接的对端。
    socklen_t to_length{0};      ///< 目标地址长度。
};

/** @brief 可选的 Socket 等待后端，默认使用当前 IOManager 或 poll。 */
class SocketWaiter {
public:
    virtual ~SocketWaiter() = default;
    /// @brief 等待。
    virtual int wait(SocketHandle fd, io::IOEvent event,
                     std::chrono::milliseconds timeout) = 0;
};

/** @brief RAII Socket。支持线程与 Fiber 共同访问，但不允许同一方向多处消费协议。 */
class Socket final : public std::enable_shared_from_this<Socket> {
public:
    using Ptr = std::shared_ptr<Socket>;
    using Duration = std::chrono::milliseconds;
    // H-02/H-03：超时是三态（0 / 有限 / max），靠运行期检查拒绝非法值。
    // 该检查成立的前提是 rep 有符号，否则 `count() < 0` 永远为假。
    static_assert(std::is_signed<Duration::rep>::value,
                  "Socket::Duration 的 rep 必须是有符号数，否则无法识别负超时");

    /// @brief 单次批量收发允许的最大条数（与内核 UIO_MAXIOV 对齐）。
    static constexpr std::size_t kMaxBatch = 1024;
    /// @brief 创建 TCP socket。
    static Ptr CreateTCP(int family = AF_INET);
    /// @brief 创建 UDP socket。
    static Ptr CreateUDP(int family = AF_INET);
    /// @brief 创建 Unix 域 socket。
    static Ptr CreateUnix(bool datagram = false);
    /// @brief 接管已有 fd 构造 Socket。
    static Ptr FromFd(SocketHandle fd, int family, int type, int protocol = 0,
                      bool owner = true);
    /**
     * @brief 给一个已建立的 TCP socket 开启 `TCP_NODELAY`（关闭 Nagle）。
     * @param fd 内核文件描述符；调用方负责保证它仍有效。
     * @return 成功返回 true；fd 无效、不是 TCP（UDP / Unix socket 返回
     *         `EOPNOTSUPP`）或 `setsockopt` 失败返回 false。
     * @note 只影响本端发送：小包不再等待前一个未确认小包的 ACK 才发。
     *       本库在 `accept()` 里自动调用（见 `TcpNoDelayDefault()`），
     *       直接用 `::accept` 的协议实现（如 `Socks5Server`）需要自行调用。
     */
    static bool SetTcpNoDelay(SocketHandle fd) noexcept;
    /**
     * @brief 设置 `accept()` 返回的新 TCP 连接是否默认开启 `TCP_NODELAY`。
     * @details 默认开启。关闭只用于「修复前行为」的对比实验与回归定位；
     *          生产路径不应关闭——不关 Nagle 时小包往返会被延迟 ACK 压成
     *          约 40ms（见 `docs/reports/2026-10-31-http-perf.md` 第 6.1 节）。
     * @param enabled [in] true 让新 accept 的 TCP 连接默认开 TCP_NODELAY；false 关闭，仅用于对比实验与回归定位。
     */
    static void SetTcpNoDelayDefault(bool enabled) noexcept;
    /// @brief 查询 `accept()` 是否自动开启 `TCP_NODELAY`（默认 true）。
    /// @return 当前进程级默认值；默认 true，只影响之后 accept 的新连接。
    static bool TcpNoDelayDefault() noexcept;
    ~Socket();

    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    /**
     * @brief 返回当前底层文件描述符，供诊断或传给外部系统调用。
     * @note 返回的是**瞬时值**，不进入 `begin_operation` 的 in-flight 保护：
     *       取到之后若发生 `close()` 或 fd 复用，该值即失效（ABA）。库内部的
     *       读写、accept、connect、选项查询与地址查询都会自行固定 fd，
     *       **调用方不应跨操作持有本返回值**。
     * @return 瞬时 fd 值；仅在本次调用瞬间有效，调用方不得跨操作持有，也不得据此 close。
     */
    SocketHandle fd() const noexcept;
    /// @brief 返回 socket 地址族。
    int family() const noexcept { return m_family; }
    /// @brief 返回 socket 类型。
    int type() const noexcept { return m_type; }
    /// @brief 返回 socket 协议号。
    int protocol() const noexcept { return m_protocol; }
    /// @brief 返回 fd 是否有效。
    bool valid() const noexcept;
    /// @brief 返回是否已连接。
    bool connected() const noexcept;
    /// @brief 返回最近一次系统错误码。
    int last_error() const noexcept;
    /**
     * @brief 移交底层文件描述符。
     * @details 若 Fiber 无法等待在途操作，则返回 `kInvalidSocket` 并转为延迟关闭；
     *          最后一个在途操作结束时关闭本对象拥有的 fd。
     * @return 成功移交的 fd；失败返回 `kInvalidSocket`。
     */
    SocketHandle release() noexcept;
    /// @brief 设置等待器，供调度器挂接就绪等待。
    void set_waiter(std::shared_ptr<SocketWaiter> waiter) noexcept;

    /// @brief 绑定本地地址。
    bool bind(const Address& address);
    /// @brief 开始监听。
    bool listen(int backlog = SOMAXCONN);
    /// @brief 接受一条新连接。
    Ptr accept(Duration timeout = Duration::max());
    /// @brief 连接对端地址。
    bool connect(const Address& address, Duration timeout = Duration::max());
    /// @brief 关闭旧 fd 后重新连接。
    bool reconnect(Duration timeout = Duration::max());
    /**
     * @brief 关闭 Socket，并等待在途操作退出。
     * @details 当前上下文无法 park 时返回 false，最终关闭交由最后一个
     *          在途操作完成，避免 fd 泄漏。
     * @return true 表示已关闭并等到在途操作退出；false 表示当前上下文无法 park，最终关闭交由最后一个在途操作完成（不会泄漏 fd）。
     */
    bool close() noexcept;
    /** @brief 半关闭连接，how 取 SHUT_RD/SHUT_WR/SHUT_RDWR。
     * @param how [in] SHUT_RD、SHUT_WR 或 SHUT_RDWR。
     * @return true 表示半关闭成功；false 表示系统调用失败（errno 可查）或 socket 已关闭。
     */
    bool shutdown(int how) noexcept;

    /**
     * @brief 单次 write 语义：发起一次 sendmsg(2)，允许短写。
     *
     * @param data [in] 待发送缓冲区首地址；length > 0 时不可为 nullptr；
     *        仅调用期间借用，返回后不再访问。
     * @param length [in] 待发送字节数；0 表示空写，直接返回 {0, 0}。
     * @param flags [in] 透传给 sendmsg(2) 的 flags；内部始终附加
     *        MSG_NOSIGNAL。
     * @param timeout [in] 发送缓冲满时的最长等待；Duration::max() 表示
     *        采用 send_timeout()（默认无限）。
     *
     * @return transferred 为本次已交给内核的字节数，可能小于 length。
     *
     * ## 定位
     * 小包的单次提交点：长度小于内核发送缓冲、只需一次 write 的场景用它；
     * 大包、循环写、或需要「全部发完」语义时必须用 SendAll()。
     *
     * ## 并发/失败语义
     * - 部分成功也返回 ok() == true（与 Go Write 的语义不同），按 Go
     *   Write 的用法直接使用会静默丢数据；
     * - 调用约束：任意线程或受管 Fiber，内部通过挂起等待可写；
     * - 不变量：ok() 只表示「写入了非负字节且无错误」，不代表全量。
     */
    SocketResult send(const void* data, std::size_t length, int flags = 0,
                      Duration timeout = Duration::max());
    /**
     * @brief 循环发送直到 length 字节全部写完（Go Write 的全量语义）。
     *
     * @param data [in] 待发送缓冲区首地址；length > 0 时不可为 nullptr；
     *        仅调用期间借用，返回后不再访问。
     * @param length [in] 待发送字节数；0 表示空写，直接返回 {0, 0}。
     * @param flags [in] 透传给 sendmsg(2) 的 flags；内部始终附加
     *        MSG_NOSIGNAL，调用方不必处理 SIGPIPE。
     * @param timeout [in] 整次调用的总超时（不是每轮的超时）；
     *        Duration::max() 表示采用 send_timeout()（默认无限）。
     *
     * @return
     * - ok() == true 且 transferred == length：全部发完——调用方可以释放
     *   缓冲区，不必再重试；
     * - transferred >= 0 且 error != 0：部分发送后失败（超时 / 取消 /
     *   对端关闭）；transferred 是已进入内核的字节数，调用方必须从
     *   data + transferred 继续，不能重发前缀；
     * - transferred == -1：一个字节也没发出，按 error 处理。
     *
     * ## 定位
     * 写路径的完整提交点。send() 是单次 write（部分成功也算 ok()），大包
     * 直接用 send() 会静默丢数据；本函数在内部循环到全量或错误为止，是
     * 「小包用 send、大包/循环用 SendAll」的分界线。
     *
     * ## 并发/失败语义
     * - 调用约束：与 send() 相同，任意线程或受管 Fiber；整个循环只做一次
     *   begin_operation，超时覆盖全部重试；
     * - 原子性：不保证——中途失败时前缀已进入内核，调用方只能续传；
     * - 不变量：ok() 为真当且仅当 transferred == length；失败时
     *   0 <= transferred <= length（返回 -1 表示零进展）。
     */
    SocketResult SendAll(const void* data, std::size_t length, int flags = 0,
                         Duration timeout = Duration::max());
    /**
     * @brief 单次读：最多读 length 字节，短读合法（与 Go Read 不同）。
     *
     * @param data [in] 接收缓冲区首地址；length > 0 时不可为 nullptr；
     *        仅调用期间借用。
     * @param length [in] 缓冲区字节数；0 表示空读，直接返回 {0, 0}。
     * @param flags [in] 透传给 recvmsg(2) 的 flags。
     * @param timeout [in] 本次等待上限（毫秒）。**三态**：
     *        - `Duration::max()`（默认）：**不是**「无限」，而是「回落到
     *          `recv_timeout()` 配置」；只有配置也是 max 时才真正无限（H-03）；
     *        - 有限正数：本次最多等这么久；
     *        - `Duration(0)`：**合法的「不等待」**——预算已耗尽，socket 不可读
     *          时立即返回 `{-1, ETIMEDOUT}`。这不是「清除超时」，POSIX
     *          `SO_RCVTIMEO={0,0}` 与本 API 语义相反（H-02）；
     *        - 负数：非法，返回 `{-1, EINVAL}`。
     *
     * @return transferred >= 0 为本次读到的字节数；-1 且 error 非 0 为错误。
     *
     * ## 定位
     * 读路径的单次提交点；协议层需要「恰好 n 字节」时必须自己循环。
     * 用 0 当「无限」会得到秒断，用 max 当「无限」会被 socket 配置截断。
     */
    SocketResult recv(void* data, std::size_t length, int flags = 0,
                      Duration timeout = Duration::max());
    /// @brief 分散写（writev 语义）。
    SocketResult sendv(const iovec* buffers, std::size_t count, int flags = 0,
                       Duration timeout = Duration::max());
    /// @brief 分散读（readv 语义）。
    SocketResult recvv(iovec* buffers, std::size_t count, int flags = 0,
                       Duration timeout = Duration::max());
    /// @brief 向指定地址发送数据报。
    SocketResult send_to(const void* data, std::size_t length, const Address& to,
                         int flags = 0, Duration timeout = Duration::max());
    /// @brief 接收数据报并返回来源地址。
    SocketResult recv_from(void* data, std::size_t length, AddressPtr& from,
                           int flags = 0, Duration timeout = Duration::max());

    /**
     * @brief 一次 recvmmsg(2) 收取多个数据报（UDP 批量接收）。
     * @param entries 槽位数组，每项由调用方提供独立缓冲区。
     * @param count 槽位数量，范围 1..kMaxBatch。
     * @param flags 透传给 recvmmsg 的 flags（如 MSG_TRUNC）。
     * @param timeout 无数据时的最长等待；Duration::max() 表示采用 recv 超时。
     * @return `transferred` 为实际收包数（1..count）；完全失败时为 -1，
     *         `error` 给出 errno（超时 ETIMEDOUT、取消 ECANCELED、关闭 EBADF）。
     * @note 非阻塞语义：只取「当前内核队列里已到达」的包，不承诺凑满 count。
     *       这正是批量场景要的——一次系统调用带走所有已就绪数据报。
     *       返回后第 i 个槽位的 `received` / `from` 才有效（i < transferred）。
     * @note **平台差异（Windows）**：Linux 是一次 `recvmmsg(2)`；Windows 没有
     *       `recvmmsg`，实现为**循环 `WSARecvMsg`**（每个槽位一次系统调用），
     *       但语义等价：仍然「一包一槽位」保持数据报边界、遇到无数据立即返回
     *       已收条数、一条都没收到才等 timeout。性能低于 Linux 的单次批量调用，
     *       这是已知代价；不要依赖「一次调用只陷入内核一次」做容量估算。
     */
    SocketResult recv_batch(RecvBatchEntry* entries, std::size_t count,
                            int flags = 0, Duration timeout = Duration::max());

    /**
     * @brief 一次 sendmmsg(2) 发送多个数据报（UDP 批量发送）。
     * @param entries 待发送的数据报数组，每项自带 data/length/目标地址。
     * @param count 条数，范围 1..kMaxBatch。
     * @param flags 透传给 sendmmsg 的 flags（内部始终附加 MSG_NOSIGNAL）。
     * @param timeout 缓冲区满时的最长等待；Duration::max() 表示采用 send 超时。
     * @return `transferred` 为**成功提交给内核的条数**，可能小于 count；
     *         调用方应把 [transferred, count) 作为下一批继续。只有一条都
     *         没发出时才返回 -1，`error` 给出 errno。
     * @note 部分成功不重试：重试会重复发送已经进入内核的数据报。
     * @note **平台差异（Windows）**：Linux 是一次 `sendmmsg(2)`；Windows 实现为
     *       **循环 `WSASendMsg`**（每条一次系统调用），语义等价：每 entry 独立
     *       成一个数据报（UDP 边界不变）、部分成功返回已提交条数、第一条就
     *       缓冲区满时按 timeout 等待后重试。性能低于 Linux 的批量系统调用。
     */
    SocketResult send_batch(const SendBatchEntry* entries, std::size_t count,
                            int flags = 0, Duration timeout = Duration::max());

    /**
     * @brief 用 sendfile(2) 零拷贝把文件内容发送到本 socket（TCP 文件传输）。
     * @param in_fd 输入文件描述符（普通文件或 memfd）。
     * @param offset 非空时从 *offset 起发送并推进它；为空时用文件当前偏移并推进。
     * @param count 期望发送的字节数。
     * @param timeout 发送缓冲区满时的最长等待。
     * @return `transferred` 为已发送字节数（可能小于 count：对端关闭、
     *         超时或文件提前 EOF）；完全失败时 -1 并给出 errno。
     * @note 数据不经过用户态缓冲区，由内核页缓存直接 DMA 到网卡。
     *       中途出错时返回已发送字节数（error=0），调用方按
     *       `transferred < count` 判断是否继续，文件偏移已由内核推进。
     */
    SocketResult send_file(SocketHandle in_fd, off_t* offset, std::size_t count,
                           Duration timeout = Duration::max());

    /// @brief 返回本地地址。
    AddressPtr local_address() const;
    /// @brief 返回对端地址。
    AddressPtr remote_address() const;
    /**
     * @brief 设置本 socket 的默认读超时（`recv()` 未显式传 timeout 时生效）。
     *
     * @param timeout [in] 读等待上限，单位毫秒（`Duration = milliseconds`）。
     *        **只接受正数或 `Duration::max()`**：
     *        - `Duration(0)` 与负数**非法**，返回 false 且不改变当前配置；
     *        - `Duration::max()` 表示无限等待（清空默认超时）。
     *
     * @return true 表示已写入并同步到 FdManager；false 表示参数非法或 socket
     *         已进入关闭流程——调用方**必须**检查返回值。
     *
     * ## 语义（H-02 的核心：与 POSIX/Go 相反）
     * POSIX `SO_RCVTIMEO = {0,0}` 与 Go `SetReadDeadline(time.Time{})` 都表示
     * **清除超时**；本 API 的 `0` 若被接受只会表示「预算已耗尽、立即超时」。
     * 因此这里把 `0` 定为非法，清除请显式调用 `clear_recv_timeout()`。
     * 这是**持久配置**：一次设置影响该 socket 之后所有 recv。
     */
    bool set_recv_timeout(Duration timeout);
    /**
     * @brief 设置本 socket 的默认写超时（`send()`/`SendAll()` 未显式传参时生效）。
     * @param timeout [in] 同上：只接受正数或 `Duration::max()`；0 与负数返回 false。
     * @return true 写入成功；false 参数非法或 socket 已关闭。
     */
    bool set_send_timeout(Duration timeout);
    /// @brief 清除读超时（等价于 `set_recv_timeout(Duration::max())`）。
    /// @return 同 set_recv_timeout(Duration::max())：true 表示已恢复无限等待，false 表示 socket 已关闭。
    bool clear_recv_timeout() { return set_recv_timeout(Duration::max()); }
    /// @brief 清除写超时（等价于 `set_send_timeout(Duration::max())`）。
    /// @return 同 set_send_timeout(Duration::max())：true 表示已恢复无限等待，false 表示 socket 已关闭。
    bool clear_send_timeout() { return set_send_timeout(Duration::max()); }
    /// @brief 当前默认读超时；`Duration::max()` 表示无限。
    /// @return 当前默认读超时；Duration::max() 表示无限等待。
    Duration recv_timeout() const noexcept;
    /// @brief 当前默认写超时；`Duration::max()` 表示无限。
    /// @return 当前默认写超时；Duration::max() 表示无限等待。
    Duration send_timeout() const noexcept;
    /// @brief 设置 socket 选项。
    bool set_option(int level, int option, const void* value, socklen_t length);
    /// @brief 读取 socket 选项。
    bool get_option(int level, int option, void* value, socklen_t* length) const;
    /** @brief 跨线程取消当前读等待；成功表示取消代际已发布。
     * @return true 表示取消代际已发布、正在进行的读会被唤醒；false 表示当前没有等待者或 socket 已关闭。
     */
    bool cancel_read() noexcept;
    /** @brief 跨线程取消当前写等待；成功表示取消代际已发布。
     * @return true 表示取消代际已发布、正在进行的写会被唤醒；false 表示当前没有等待者或 socket 已关闭。
     */
    bool cancel_write() noexcept;

private:
    /**
     * @brief 为一次系统调用固定 fd 和代际，阻止 close 期间新操作进入。
     * @details 热路径**不加锁**：一次 `m_inflight.fetch_add` + 两次原子读
     *          （关闭标志、fd 快照）。自引用只在 0→1 边界提升一次并缓存到
     *          `m_inflight_keepalive`，不再每次操作 `shared_from_this()`。
     *          与 `close()` 的线性化见 socket.cpp 的实现注释。
     */
    bool begin_operation(SocketHandle& fd) noexcept;
    /** @brief 系统调用结束后减少 in-flight 计数并唤醒关闭者。 */
    void end_operation() noexcept;
    /** @brief 0→1 边界安装自引用；对象不由 shared_ptr 管理时返回 false。 */
    bool InstallKeepalive() noexcept;
    /**
     * @brief 等待关闭流程达到指定状态。
     * @param wait_fd_closed 为 true 时等待 fd 彻底失效，否则只等待在途操作归零。
     * @return 状态达到返回 true；调度器关闭导致 Fiber 无法继续等待时返回 false。
     * @note 使用混合条件变量，避免受管 Fiber 在等待关闭时阻塞 carrier 线程。
     */
    bool wait_close_state(bool wait_fd_closed) noexcept;
    /** @brief 唯一最终关闭者；仅在关闭待处理且在途计数归零时执行。 */
    void finalize_deferred_close() noexcept;
    /** @brief 查询 Socket 是否已经进入关闭/释放阶段。 */
    bool is_closing() const noexcept;
    Socket(int family, int type, int protocol, SocketHandle fd, bool owner);
    bool init_nonblock();
    int wait_ready(SocketHandle fd, io::IOEvent event, Duration timeout,
                   std::uint64_t cancel_generation);
    bool wait_or_retry(SocketHandle fd, io::IOEvent event, Duration& remaining,
                       std::chrono::steady_clock::time_point started,
                       std::uint64_t cancel_generation);
    SocketResult send_impl(SocketHandle fd, const msghdr* message, int flags,
                           Duration timeout, std::uint64_t cancel_generation);
    SocketResult recv_impl(SocketHandle fd, msghdr* message, int flags, Duration timeout,
                           std::uint64_t cancel_generation);
    SocketResult recv_batch_impl(SocketHandle fd, RecvBatchEntry* entries, std::size_t count,
                                 int flags, Duration timeout,
                                 std::uint64_t cancel_generation);
    SocketResult send_batch_impl(SocketHandle fd, const SendBatchEntry* entries,
                                 std::size_t count, int flags, Duration timeout,
                                 std::uint64_t cancel_generation);
    SocketResult send_file_impl(SocketHandle fd, SocketHandle in_fd, off_t* offset,
                                std::size_t count,
                                Duration timeout, std::uint64_t cancel_generation);
    SocketHandle m_fd{kInvalidSocket};
    int m_family{AF_UNSPEC};
    int m_type{0};
    int m_protocol{0};
    bool m_owner{true};
    bool m_connected{false};
    // 超时只有「快照」语义：send/recv 每次调用读一次配置。改成原子毫秒计数后，
    // 热路径不再为了读一次超时去抢 m_mutex（每次系统调用省一次 lock/unlock）。
    std::atomic<std::int64_t> m_recv_timeout{Duration::max().count()};
    std::atomic<std::int64_t> m_send_timeout{Duration::max().count()};
    // m_closing 的只读镜像：is_closing() 在 send/recv 重试循环里反复调用，
    // 原来是每次一把 m_mutex；关闭标记一旦为真就永久为真，适合原子发布。
    std::atomic<bool> m_closing_flag{false};
    AddressPtr m_remote;
    std::shared_ptr<SocketWaiter> m_waiter;
    mutable std::mutex m_mutex;
    // ParkingCondition 复用 m_mutex 保护的谓词，普通线程阻塞等待、受管
    // Fiber park；close/release 等待在途操作时不会占住 M，也不会丢通知。
    core::ParkingCondition m_operation_condition;
    // in-flight 计数改成原子：send/recv 热路径只做一次 fetch_add/fetch_sub，
    // 不再为每次系统调用抢 m_mutex；只有 0↔1 边界与关闭路径才碰锁。
    // 谓词（等待 inflight 归零）用 acquire 读，保证 fd 关闭前的可见性。
    std::atomic<std::size_t> m_inflight{0};
    // m_fd 的无锁只读快照：begin_operation 免锁取 fd；所有写 m_fd 的路径
    // （构造失败 / close / release / 延迟关闭）都必须在同一临界区内同步它，
    // 且顺序为「先置 m_closing_flag，再更新此快照」，见 socket.cpp。
    std::atomic<SocketHandle> m_fd_fast{kInvalidSocket};
    // 在途操作期间自持有对象，防止最后一个外部 shared_ptr 释放后提前析构。
    std::shared_ptr<Socket> m_inflight_keepalive;
    bool m_closing{false};
    // 当前执行上下文无法等待时，由最后一个操作接管 fd 的关闭责任。
    bool m_close_pending{false};
    std::uint64_t m_generation{1};
    std::atomic<std::uint64_t> m_read_cancel_generation{0};
    std::atomic<std::uint64_t> m_write_cancel_generation{0};
};

/** @brief 读写字节流接口，自动处理 partial I/O。 */
class SocketStream final {
public:
    using Ptr = std::shared_ptr<SocketStream>;
    explicit SocketStream(Socket::Ptr socket, bool owner = true);
    ~SocketStream();
    SocketStream(const SocketStream&) = delete;
    SocketStream& operator=(const SocketStream&) = delete;
    /// @brief 读取字节；返回实际字节数或负数错误。
    ssize_t read(void* data, std::size_t length);
    /// @brief 写入字节；返回实际字节数或负数错误。
    ssize_t write(const void* data, std::size_t length);
    /// @brief 分散读。
    ssize_t readv(iovec* buffers, std::size_t count);
    /// @brief 分散写。
    ssize_t writev(const iovec* buffers, std::size_t count);
    /// @brief 写满全部字节后才返回。
    bool write_all(const void* data, std::size_t length);
    /// @brief 关闭 socket。
    bool close() noexcept;
    /// @brief 返回是否已连接。
    bool connected() const noexcept;
    /// @brief 返回套接字。
    Socket::Ptr socket() const noexcept { return m_socket; }

private:
    Socket::Ptr m_socket;
    bool m_owner{true};
};

}  // namespace go2cpp::net

/** @brief Go 风格的地址解析和 Dial/Listen 便捷入口。 */
namespace go2cpp::net {
/// @brief 把 host:port 解析为 TCP 地址，family 限定地址族。
AddressPtr ResolveTCPAddr(const std::string& host, std::uint16_t port,
                          int family = AF_UNSPEC);
/// @brief 把 host:port 解析为 UDP 地址，family 限定地址族。
AddressPtr ResolveUDPAddr(const std::string& host, std::uint16_t port,
                          int family = AF_UNSPEC);
/// @brief 建立 TCP 连接。
Socket::Ptr DialTCP(const std::string& host, std::uint16_t port,
                    Socket::Duration timeout = Socket::Duration::max());
/// @brief 建立 UDP 连接。
Socket::Ptr DialUDP(const std::string& host, std::uint16_t port,
                    Socket::Duration timeout = Socket::Duration::max());
/// @brief 启动 TCP 监听。
Socket::Ptr ListenTCP(const std::string& host, std::uint16_t port,
                      int backlog = SOMAXCONN);
/// @brief 启动 UDP 监听。
Socket::Ptr ListenUDP(const std::string& host, std::uint16_t port);
}  // namespace go2cpp::net

namespace go2cpp {
using net::Socket;
using net::SocketResult;
using net::SocketStream;
using net::SocketType;
using net::DialTCP;
using net::DialUDP;
using net::ListenTCP;
using net::ListenUDP;
using net::ResolveTCPAddr;
using net::ResolveUDPAddr;
}  // namespace go2cpp