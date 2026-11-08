/**
 * @file socket.cpp
 * @brief 实现 Socket 的 RAII 生命周期、poll/IOManager 等待和 partial I/O。
 * @details 系统调用只在锁外执行；Fiber 线程使用 IOManager park，普通线程使用
 *          poll，close 会先通知等待者再删除元数据和关闭 fd。
 */
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/fd_manager.hpp"
#include "go2cpp/network/hook.hpp"
#include "go2cpp/network/socket_debug.hpp"

#include "go2cpp/fiber.hpp"
#include "go2cpp/log.hpp"

#include "go2cpp/platform/net_types.hpp"
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/sendfile.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <climits>
#include <optional>
#include <vector>

#include "go2cpp/platform/socket_option.hpp"
namespace go2cpp::net {

namespace {
// ---------------------------------------------------------------------------
// 原生句柄边界
// ---------------------------------------------------------------------------
// Socket 层对外只用 `std::intptr_t` 承载句柄：Linux 的 `fd` 是 int，Windows 的
// `SOCKET` 是 64 位 `UINT_PTR`。用 int 存储会在 Windows 上截断高 32 位，使
// 句柄永远无效（P0）。这里把「平台原生类型 ↔ intptr_t」的转换与关闭分派
// 收敛到两个函数，调用点不再各写一次 static_cast。
#if defined(_WIN32)
using NativeSocket = SOCKET;
#else
using NativeSocket = int;
#endif

/// @brief 原生句柄 → 内部存储类型。
/// @param handle [in] 平台原生句柄；Linux int / Windows `SOCKET`。
/// @return 无符号位模式保持的 `std::intptr_t`；无效值（-1 / INVALID_SOCKET）仍为负。
inline std::intptr_t ToIntPtr(NativeSocket handle) noexcept {
#if defined(_WIN32)
    return reinterpret_cast<std::intptr_t>(handle);
#else
    return static_cast<std::intptr_t>(handle);
#endif
}

/// @brief 内部存储类型 → 平台原生句柄（系统调用边界使用）。
/// @param handle [in] 内部句柄；调用方保证来自 ToIntPtr 或 >= 0。
/// @return 平台原生句柄；Linux 上等价于 static_cast<int>。
inline NativeSocket ToNative(std::intptr_t handle) noexcept {
#if defined(_WIN32)
    return reinterpret_cast<SOCKET>(handle);
#else
    return static_cast<int>(handle);
#endif
}

/// @brief 关闭原生 socket 句柄（Linux `close` / Windows `closesocket`）。
/// @param handle [in] 要关闭的句柄；-1 视为已关闭。
/// @return true=关闭成功；false=失败（errno/WSAGetLastError 已设置）。
inline bool CloseNative(std::intptr_t handle) noexcept {
#if defined(_WIN32)
    return ::closesocket(ToNative(handle)) == 0;
#else
    return ::close(ToNative(handle)) == 0;
#endif
}

std::chrono::milliseconds remaining(std::chrono::milliseconds timeout,
                                    std::chrono::steady_clock::time_point start) {
    if (timeout == std::chrono::milliseconds::max()) return timeout;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    if (elapsed >= timeout) return std::chrono::milliseconds(0);
    return timeout - elapsed;
}

/// @brief 在作用域内屏蔽 SIGPIPE，并在恢复前消费本线程 pending 的 SIGPIPE。
/// @details `sendfile(2)` 没有 `MSG_NOSIGNAL` 参数：对端关闭后继续发送时，
///          内核会向调用线程投递 SIGPIPE，默认动作是终止整个进程。库不能
///          替用户改进程级 handler，因此只做线程级阻塞；析构时先 `sigtimedwait`
///          取走 pending 再恢复掩码，否则恢复的一瞬间仍会按默认动作投递。
///          参考 `src/network/http2/tls_transport.cpp` 的同类处理（同一陷阱：
///          仅阻塞不消费 pending，恢复掩码时仍会杀死进程）。
class ScopedSigpipeBlock {
public:
    ScopedSigpipeBlock() {
        ::sigemptyset(&m_blocked);
        ::sigaddset(&m_blocked, SIGPIPE);
        m_active = ::pthread_sigmask(SIG_BLOCK, &m_blocked, &m_previous) == 0;
    }
    ~ScopedSigpipeBlock() {
        if (!m_active) return;
        sigset_t pending;
        if (::sigpending(&pending) == 0 && ::sigismember(&pending, SIGPIPE) == 1) {
            struct timespec zero {};
            siginfo_t info {};
            while (::sigtimedwait(&m_blocked, &info, &zero) == SIGPIPE) {
            }
        }
        ::pthread_sigmask(SIG_SETMASK, &m_previous, nullptr);
    }
    ScopedSigpipeBlock(const ScopedSigpipeBlock&) = delete;
    ScopedSigpipeBlock& operator=(const ScopedSigpipeBlock&) = delete;

private:
    sigset_t m_previous{};
    sigset_t m_blocked{};
    bool m_active{false};
};

/// @brief `accept()` 新连接是否自动开启 TCP_NODELAY 的进程级开关。
/// @details 读多写少；用原子变量，测试里做「关闭 / 开启」A/B 对比时无数据竞争。
std::atomic<bool> g_tcp_nodelay_default{true};

int poll_wait(std::intptr_t fd, short events, std::chrono::milliseconds timeout) {
    // Linux 的 poll(2) 只接受 int fd；句柄在 Socket 层用 intptr_t 承载，
    // 这里显式收窄（Linux fd 必在 int 范围）。Windows 走 WSAPoll 后端，
    // 不经过本函数。
    pollfd descriptor{static_cast<int>(fd), events, 0};
    const int milliseconds = timeout == std::chrono::milliseconds::max()
        ? -1 : static_cast<int>(std::min<std::int64_t>(timeout.count(), INT_MAX));
    for (;;) {
        const int result = ::poll(&descriptor, 1, milliseconds);
        if (result >= 0) {
            if (result == 0) return ETIMEDOUT;
            if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) return descriptor.revents & POLLNVAL ? EBADF : 0;
            return 0;
        }
        if (errno != EINTR) return errno;
    }
}
}

// ---------------------------------------------------------------------------
// Socket 生命周期观察者（可选钩子；基座不依赖 MCP）。
// ---------------------------------------------------------------------------
// 职责：把「创建 / 关闭 / 移交」三个生命周期点以进程级回调的形式暴露给上层
// 模块（当前使用方是 MCP 的 socket 自动登记）。方向必须是 network ← 上层：
// 本文件不 include 任何 mcp 头、不链接 mcp 目标，只导出一个 C 链接的函数
// 指针槽位，由 MCP 侧在启动时通过 `go2cpp_network_set_socket_observer`
// 安装。未安装时热路径只有一次 acquire 原子读；安装后创建/关闭各回调一次。
//
// 关闭事件在 `::close(fd)` **之前**发出：此时 fd 仍指向本 socket，观察者
// 可以用 `/proc/self/fd` 的 inode 校验身份；fd 被复用时不会误注销新登记。
//
// `GO2CPP_SOCKET_OBSERVER=0` 可在编译期整体裁剪（默认 1）。
#ifndef GO2CPP_SOCKET_OBSERVER
#define GO2CPP_SOCKET_OBSERVER 1
#endif

namespace {
#if GO2CPP_SOCKET_OBSERVER
/// 事件码与 `mcp/include/mcp/tools/socket_autoregister.hpp` 的 C ABI 对齐，
/// 改动必须两边同步（mcp 测试会断言数值一致）。
constexpr int kSocketObserverCreated = 1;   ///< fd 已创建（含 accept）。
constexpr int kSocketObserverClosed = 2;    ///< fd 即将关闭，仍然有效。
constexpr int kSocketObserverDetached = 3;  ///< release()：fd 已移交给调用方。

// 观察者 C ABI 固定为 `(int, int)`：MCP 侧按此签名手工声明
// （mcp/include/mcp/tools/socket_autoregister.hpp），不能随本层扩宽而破坏
// 二进制兼容。Linux fd 总在 int 范围内，转换无损。
using SocketObserverFn = void (*)(int fd, int event);
/// 观察者槽位；默认空（未安装），此时所有挂接点只剩一次原子读。
std::atomic<SocketObserverFn> g_socket_observer{nullptr};

/// 通知观察者；观察者抛出的异常绝不允许打断 socket 生命周期。
void NotifySocketObserver(std::intptr_t fd, int event) noexcept {
    if (fd < 0) return;
    const SocketObserverFn observer =
        g_socket_observer.load(std::memory_order_acquire);
    if (observer == nullptr) return;
    try {
        // ABI 是 int（见 SocketObserverFn 注释）；仅 Linux 安装观察者。
        observer(static_cast<int>(fd), event);
    } catch (...) {
        // 观测失败不影响 socket 本身；上层自行决定是否记录错误。
    }
}
#endif
}  // namespace

/// @brief 安装/卸载进程级 socket 生命周期观察者（传 nullptr 即卸载）。
/// @note C 链接：MCP 等上层模块无需链接本仓库的 C++ 符号即可安装。
extern "C" void go2cpp_network_set_socket_observer(void (*observer)(int, int)) {
#if GO2CPP_SOCKET_OBSERVER
    g_socket_observer.store(observer, std::memory_order_release);
#else
    (void)observer;
#endif
}

Socket::Socket(int family, int type, int protocol, std::intptr_t fd, bool owner)
    : m_fd(fd), m_family(family), m_type(type), m_protocol(protocol), m_owner(owner) {
    if (m_fd >= 0) {
        const int saved_errno = errno;
        if (!init_nonblock()) {
            const int error = errno == 0 ? EIO : errno;
            // owner=false 时 fd 仍归调用方，不能替调用方关闭；owner=true
            // 时构造失败必须释放 fd，避免留下不可等待的阻塞句柄。
            if (m_owner) {
                (void)CloseNative(m_fd);
            }
            m_fd = -1;
            errno = error;
            return;
        }
        errno = saved_errno;
        FdManager::instance().get(m_fd, true);
        // 无锁快照：必须在对象对外可见（FromFd 返回）之前发布。
        m_fd_fast.store(m_fd, std::memory_order_release);
#if GO2CPP_SOCKET_OBSERVER
        // 唯一创建点：socket()/socketpair()/accept4() 出来的 fd 都经过这里
        // 进入观察者；构造失败（init_nonblock 失败）时不发通知。
        NotifySocketObserver(m_fd, kSocketObserverCreated);
#endif
    }
}
Socket::~Socket() { close(); }
Socket::Ptr Socket::FromFd(std::intptr_t fd, int family, int type, int protocol,
                           bool owner) {
    if (fd < 0) return {};
    auto socket = Ptr(new Socket(family, type, protocol, fd, owner));
    if (!socket->valid()) return {};
    return socket;
}
Socket::Ptr Socket::CreateTCP(int family) {
    // `socket(2)` 在 Linux 返回 int，Windows 返回 64 位 `SOCKET`；
    // 先经 ToIntPtr 提升再存进 intptr_t，避免高 32 位被截断。
    const std::intptr_t fd =
        ToIntPtr(::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0));
    return fd < 0 ? Ptr{} : FromFd(fd, family, SOCK_STREAM, 0);
}
Socket::Ptr Socket::CreateUDP(int family) {
    const std::intptr_t fd =
        ToIntPtr(::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    return fd < 0 ? Ptr{} : FromFd(fd, family, SOCK_DGRAM, 0);
}
Socket::Ptr Socket::CreateUnix(bool datagram) {
    const int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
    const std::intptr_t fd = ToIntPtr(::socket(AF_UNIX, type | SOCK_CLOEXEC, 0));
    return fd < 0 ? Ptr{} : FromFd(fd, AF_UNIX, type, 0);
}
/**
 * @brief 登记一次在途操作，并把当前 fd 交给调用方。
 *
 * ## 定位
 * `Socket` 的每个系统调用（recv/send/accept/connect/bind/listen/set_option…）
 * 都必须先走这里：它保证「关闭」不会在系统调用中途把 fd 抽走。上层的
 * `SocketStream`、`http2::FiberTransport`、benchmark 的服务端循环都依赖它。
 *
 * ## 热路径（不加锁）
 * step1. `m_inflight.fetch_add(1, acq_rel)` —— 唯一一次原子 RMW；
 * step2. 读 `m_closing_flag`（seq_cst）：关闭已开始则回滚并返回 EBADF；
 * step3. **只有 0→1 边界**才 `shared_from_this()` 提升一次自引用并存进
 *        `m_inflight_keepalive`；其余在途操作直接复用，不再每包一次原子提升
 *        （原来每次 recv/send 都要 weak→strong 再析构，共两次原子 RMW）；
 * step4. 读 `m_fd_fast` 快照并返回给调用方（每次 op 不再抢 m_mutex）。
 *
 * ## 与关闭的线性化（为什么无锁也安全）
 * 关闭方先 `m_closing_flag.store(true, release)`，再等 `m_inflight` 归零；
 * 两侧的 RMW/读都用 seq_cst（或与之构成 acquire/release 的 acq_rel），因此：
 *  - begin 的 fetch_add 若发生在关闭方读 inflight 之前，关闭方看到 ≥1，
 *    不会关闭 fd；begin 随后读到 closing=true，回滚并返回 EBADF，绝不把
 *    可能被复用的旧 fd 交给系统调用；
 *  - 反之关闭方先看到 0 并关闭 fd，begin 的 closing 检查（seq_cst）必然
 *    读到 true，同样回滚。
 * 两条路径都不存在「用已关闭 fd 做系统调用」的窗口，也不需要每 op 加锁。
 *
 * ## 配对
 * 必须与 `end_operation()` 成对；漏掉会让 `release()` 永远等不到 inflight 归零，
 * 关闭路径卡死。
 */
bool Socket::begin_operation(std::intptr_t& fd) noexcept {
    const std::size_t prev = m_inflight.fetch_add(1, std::memory_order_acq_rel);
    if (m_closing_flag.load(std::memory_order_seq_cst)) {
        end_operation();  // 走统一归零路径：可能正是关闭者等待的最后一次递减。
        errno = EBADF;
        return false;
    }
    if (prev == 0 && !InstallKeepalive()) {
        end_operation();
        errno = EBADF;
        return false;
    }
    const std::intptr_t snapshot = m_fd_fast.load(std::memory_order_acquire);
    if (snapshot < 0) {
        end_operation();
        errno = EBADF;
        return false;
    }
    fd = snapshot;
    return true;
}
/**
 * @brief 0→1 边界安装自引用：整个生命周期内最多调用一次（每次「从空闲到
 *        有在途操作」的转换一次），把原来的每包两跳原子引用计数降为零。
 * @return 成功返回 true；对象不是 shared_ptr 管理（或关闭已开始）返回 false。
 * @note 拿锁是为了与 `end_operation()` 的归零释放配对；热路径（inflight>0）
 *       不经过这里，因此不影响 send/recv 的开销。
 */
bool Socket::InstallKeepalive() noexcept {
    std::shared_ptr<Socket> keep_alive;
    try {
        keep_alive = shared_from_this();
    } catch (...) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    // 拿锁期间关闭可能已经开始：再确认一次，避免给正在关闭的对象续命。
    if (m_closing_flag.load(std::memory_order_acquire)) {
        return false;
    }
    if (m_inflight_keepalive == nullptr) {
        m_inflight_keepalive = std::move(keep_alive);
    }
    return true;
}
/**
 * @brief 结束一次在途操作；关闭正在等待时，这里是收尾点。
 *
 * ## 步骤
 * step1. `m_inflight.fetch_sub(1)`，热路径直接返回（还有别的在途操作）；
 * step2. 归零时在 `m_mutex` 下把 `m_inflight_keepalive` 移到局部变量 ——
 *        保证锁外收尾期间对象不被析构；只有这一刻需要加锁；
 * step3. 若 `m_closing` 且归零：**先** `notify_all` 唤醒 `wait_close_state()`
 *        的等待者，**再** `finalize_deferred_close()`（顺序不能反：关闭者需要
 *        先看到 inflight==0 的谓词成立才继续）。
 * @note 计数异常（重复 end）时恢复 0，避免无符号下溢把关闭路径永久卡住。
 */
void Socket::end_operation() noexcept {
    const std::size_t prev = m_inflight.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 0) {
        m_inflight.store(0, std::memory_order_release);
        return;
    }
    if (prev > 1) {
        return;
    }
    bool notify = false;
    std::shared_ptr<Socket> keep_alive;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        notify = m_closing && m_inflight.load(std::memory_order_relaxed) == 0;
        // 将 self-reference 移到局部变量，确保锁外收尾完成前对象仍存活。
        keep_alive = std::move(m_inflight_keepalive);
    }
    if (notify) {
        // 等待者在同一把 m_mutex 下检查 m_inflight 并发布 ParkingCondition
        // 节点，因此更新谓词后再通知不会丢失唤醒。
        m_operation_condition.notify_all();
        finalize_deferred_close();
    }
}
bool Socket::wait_close_state(bool wait_fd_closed) noexcept {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_operation_condition.wait(lock, [this, wait_fd_closed] {
        return wait_fd_closed ? (m_fd < 0)
                              : (m_inflight.load(std::memory_order_acquire) == 0);
    });
}
void Socket::finalize_deferred_close() noexcept {
    std::intptr_t fd = -1;
    bool owner = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_close_pending || m_inflight.load(std::memory_order_acquire) != 0 || m_fd < 0) {
            return;
        }
        // 在状态锁内一次性摘除 fd，保证只有一个最终关闭者。
        fd = m_fd;
        owner = m_owner;
        m_fd = -1;
        m_fd_fast.store(-1, std::memory_order_release);
        m_owner = false;
        m_connected = false;
        m_close_pending = false;
    }
    FdManager::instance().erase(fd);
#if GO2CPP_SOCKET_OBSERVER
    // 延迟关闭与普通 close 共用同一个通知点：fd 仍有效，先通知再真正 close。
    NotifySocketObserver(fd, kSocketObserverClosed);
#endif
    if (owner) (void)CloseNative(fd);
    // 延迟关闭与普通 close 走同一个归档点：在途操作归零后只记一次。
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordClose(fd));
    m_operation_condition.notify_all();
}
bool Socket::is_closing() const noexcept {
    // 关闭标记一旦为真就永久为真，且所有把 m_fd 置 -1 的路径都先置位它，
    // 因此单次 acquire 读即可回答「还能不能用」，不必再抢 m_mutex。
    return m_closing_flag.load(std::memory_order_acquire);
}
std::intptr_t Socket::fd() const noexcept {
    // 无锁快照（与 begin_operation 取到的是同一个发布点）；语义仍是「瞬时值」，
    // 调用方不应跨系统调用持有它。
    return m_fd_fast.load(std::memory_order_acquire);
}
bool Socket::valid() const noexcept { return fd() >= 0; }
bool Socket::connected() const noexcept { std::lock_guard<std::mutex> lock(m_mutex); return m_connected; }
Socket::Duration Socket::recv_timeout() const noexcept { return Duration(m_recv_timeout.load(std::memory_order_relaxed)); }
Socket::Duration Socket::send_timeout() const noexcept { return Duration(m_send_timeout.load(std::memory_order_relaxed)); }
bool Socket::init_nonblock() {
    // 先用**原始** syscall 读标志，避免进入 Hook 的 fcntl。
    //
    // Hook 版的 fcntl 会持有全局描述符注册表递归锁直到真实 syscall 返回
    // （close/fd 复用线性化需要它）。短连接场景下每个 accept 都要构造
    // Socket，两个 fcntl 就是两次全局锁 + 两次 syscall；WSL2 实测这一个
    // 环节占 accept 路径的 ~150µs，直接把短连接吞吐压到 5k/s。
    //
    // accept4 已带 SOCK_NONBLOCK，绝大多数情况下标志已经置位，因此这里
    // 只读不写；只有确实需要**改变**状态时才走 Hook 版 fcntl，让
    // m_system_nonblocking/m_user_nonblocking 元数据与内核保持一致。
#ifdef SYS_fcntl
    const long flags = ::syscall(SYS_fcntl, static_cast<int>(m_fd), F_GETFL, 0);
#else
    const long flags = ::fcntl(static_cast<int>(m_fd), F_GETFL, 0);
#endif
    if (flags < 0) {
        return false;
    }
    if ((flags & O_NONBLOCK) == 0 &&
        ::fcntl(static_cast<int>(m_fd), F_SETFL,
                static_cast<int>(flags) | O_NONBLOCK) != 0) {
        return false;
    }
    FdManager::instance().set_nonblock(m_fd, false, true);
    // 这里不调用 hook::mark_system_nonblocking：Socket 可以包装任意来源的 fd
    // （socketpair、用户自己的 socket），强制把它纳入 Hook 的 park 路径会
    // 绕过 set_waiter() 注册的自定义等待器。只有 accept() 出来的连接明确
    // 属于运行时自己，那个调用点在 Socket::accept 里。
    return true;
}
int Socket::last_error() const noexcept {
    int error = 0; socklen_t length = sizeof(error);
    if (!get_option(SOL_SOCKET, SO_ERROR, &error, &length)) return errno;
    return error;
}
std::intptr_t Socket::release() noexcept {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_fd < 0) { m_owner = false; return -1; }
    if (m_closing) {
        lock.unlock();
        (void)wait_close_state(true);
        lock.lock();
        m_owner = false;
        return -1;
    }
    const std::intptr_t fd = m_fd;
    m_closing = true;
    m_closing_flag.store(true, std::memory_order_release);
    ++m_generation;
    lock.unlock();
    io::IOManager::NotifyCloseAll(fd);
    if (!wait_close_state(false)) {
        // 无法同步等待时不能把 fd 返回给调用方。返回 -1，并由最后一个
        // 在途操作或此处负责最终关闭，避免 fd 所有权无人承接。
        {
            std::lock_guard<std::mutex> pending_lock(m_mutex);
            m_close_pending = true;
        }
        finalize_deferred_close();
        return -1;
    }
    lock.lock();
    m_fd = -1; m_owner = false; m_connected = false;
    m_fd_fast.store(-1, std::memory_order_release);
    lock.unlock();
    if (fd >= 0) FdManager::instance().erase(fd);
#if GO2CPP_SOCKET_OBSERVER
    // 所有权移交给调用方：本对象不再管理该 fd，通知观察者移出白名单；
    // detached 不标记「已关闭」，因为 fd 仍存活、可能被业务继续使用。
    NotifySocketObserver(fd, kSocketObserverDetached);
#endif
    m_operation_condition.notify_all();
    return fd;
}
void Socket::set_waiter(std::shared_ptr<SocketWaiter> waiter) noexcept { std::lock_guard<std::mutex> lock(m_mutex); m_waiter = std::move(waiter); }

bool Socket::bind(const Address& address) {
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    const bool result = ::bind(ToNative(fd), address.addr(), address.addr_len()) == 0;
    if (!result) {
        // 先固化 errno：to_string() 可能分配内存并覆盖它。
        const int saved_errno = errno;
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("net.socket"))
            << "bind failed: " << address.to_string()
            << " errno=" << saved_errno;
    }
    end_operation(); return result;
}
bool Socket::listen(int backlog) {
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    const bool result = ::listen(ToNative(fd), backlog) == 0;
    if (!result) {
        const int saved_errno = errno;
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("net.socket"))
            << "listen failed: fd=" << fd << " backlog=" << backlog
            << " errno=" << saved_errno;
    }
    end_operation(); return result;
}
bool Socket::SetTcpNoDelay(std::intptr_t fd) noexcept {
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    const int enabled = 1;
    return ::setsockopt(ToNative(fd), IPPROTO_TCP, TCP_NODELAY, &enabled,
                        sizeof(enabled)) == 0;
}
void Socket::SetTcpNoDelayDefault(bool enabled) noexcept {
    g_tcp_nodelay_default.store(enabled, std::memory_order_release);
}
bool Socket::TcpNoDelayDefault() noexcept {
    return g_tcp_nodelay_default.load(std::memory_order_acquire);
}
/**
 * @brief 从监听 socket 接出一个已连接 fd，做成非阻塞 + TCP_NODELAY 的 Socket 对象。
 *
 * @param timeout [in] 单次 accept 的总预算时长——Duration::max() 表示不限；到点返回 ETIMEDOUT；计数单位：内部 steady_clock 时长。
 *
 * @return
 * - 非空 Socket::Ptr：新连接已创建并归属调用方（独占所有权）——调用方**必须**负责关闭；
 * - nullptr：无连接/超时/取消/系统错误，errno 已设置——调用方**不要**假定监听 fd 失效，可继续 accept。
 *
 * ## 定位
 * 监听 fd 上唯一的「接连接 + 属性纠正」点：accept4 出来的 fd 由这里决定是否交给 Hook 协作调度。
 * 写错会让新连接退回 100ms 分片轮询（每请求数十次 epoll_ctl），吞吐掉一个数量级。
 *
 * ## 步骤
 * step1. begin_operation 固化 fd 并记录读取消代际，close 与 accept 竞争时据此判定取消；
 * step2. 循环 accept4(SOCK_CLOEXEC|SOCK_NONBLOCK)，EINTR 重试，EAGAIN 转入等待；
 * step3. 成功时先 mark_system_nonblocking 纠正内核标志（否则 Hook 会误判为用户要求非阻塞而拒绝 park），再 FromFd 包装；
 * step4. 对新连接按需设 TCP_NODELAY（仅 AF_INET/AF_INET6 的 SOCK_STREAM，UDP/Unix 不设）；
 * step5. EAGAIN 时按剩余预算 wait_ready，超时置 ETIMEDOUT，等待失败则结束操作并返回空。
 *
 * ## 并发/失败语义
 * - 调用约束：同一 Socket 上的 accept 不保证并发安全，应由单一线程/单条 Fiber 调用。
 * - 原子性：end_operation 在所有出口恰好调用一次，保证 fd 引用计数与操作标志配平。
 * - 失败语义：noexcept 无关但内部不抛异常；返回空时新 fd 已被 accept4 回收，无泄漏。
 * - 不变量：返回非空时该 Socket 的 m_connected 已置真且 fd 有效；返回空时监听 fd 未被本函数关闭。
 */
Socket::Ptr Socket::accept(Duration timeout) {
    const auto start = std::chrono::steady_clock::now();
    // step1: begin_operation 固化 fd 并记录读取消代际，close 与 accept 竞争时据此判定取消。
    const auto cancel_generation = m_read_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return {};
    if (m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        errno = ECANCELED;
        end_operation();
        return {};
    }
    for (;;) {
        // step2: 循环 accept4；EINTR 重试，EAGAIN 转入等待，其它错误结束操作返回空。
        sockaddr_storage storage{}; socklen_t length = sizeof(storage);
        // Linux 的 accept4 返回 int；Windows 的 accept 返回 64 位 SOCKET。
        // 统一经 ToIntPtr 提升后再判断有效性，避免句柄高位截断。
        const std::intptr_t accepted = ToIntPtr(::accept4(
            ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length,
            SOCK_CLOEXEC | SOCK_NONBLOCK));
        // step3: 先纠正内核非阻塞标志（否则 Hook 误判为用户意图而拒绝 park），再 FromFd 包装并记录调试事件。
        if (accepted >= 0) {
            // accept4(SOCK_NONBLOCK) 的 O_NONBLOCK 是运行时为了让「先试一次」
            // 不阻塞 M 而设置的，不是用户要的 EAGAIN 语义。Hook 会把内核标志
            // 误归因为用户意图并拒绝 park，让 Socket 层退化成 100ms 分片轮询
            // （每片一次 DEL+ADD；s3 实测每请求 10.3 次 epoll_ctl、9.3 次
            // futex）。必须在 FromFd 之前纠正，保证首次 recv 就走 park 路径。
#if defined(GO2CPP_NETWORK_HOOK_ENABLED) && GO2CPP_NETWORK_HOOK_ENABLED
            go2cpp::hook::mark_system_nonblocking(accepted);
#endif
            auto result = FromFd(accepted, storage.ss_family, m_type, m_protocol);
            if (result) {
                result->m_connected = true;
                // 新连接用于 TCP 时立即关闭 Nagle：HTTP 头、WS 帧、SOCKS5
                // 握手都是小包，若等服务端前一个小包的延迟 ACK（Linux 默认
                // 40ms），一次往返就会被压成 40ms 量级。UDP 没有 accept；
                // Unix socket 不接受 IPPROTO_TCP 选项（EOPNOTSUPP），所以
                // 必须按地址族过滤，不能无条件 setsockopt。
                if (m_type == SOCK_STREAM &&
                    (storage.ss_family == AF_INET || storage.ss_family == AF_INET6) &&
                    TcpNoDelayDefault()) {
                    (void)SetTcpNoDelay(accepted);
                }
            }
            // 新连接 fd 由 accept4 创建；在唯一归属点记录一次 accept。
            GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordAccept(accepted));
            end_operation(); return result;
        }
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) { end_operation(); return {}; }
        // step4: 按剩余预算 wait_ready；预算耗尽置 ETIMEDOUT，等待失败则结束操作返回空。
        auto left = remaining(timeout, start);
        if (left.count() == 0 && timeout != Duration::max()) { errno = ETIMEDOUT; end_operation(); return {}; }
        if (wait_ready(fd, io::IOEvent::kRead, left, cancel_generation) != 0) {
            end_operation();
            return {};
        }
    }
}
/**
 * @brief 发起一次（可能异步的）连接：真调 connect，EINPROGRESS 时等可写再用 SO_ERROR 定成败。
 *
 * @param address [in] 目标地址——借用，生命周期需覆盖本次调用；家族必须与 socket 匹配。
 * @param timeout [in] 连接预算时长——Duration::max() 表示不限；到点返回 ETIMEDOUT。
 *
 * @return
 * - true：连接已建立，m_connected 已置真——调用方**必须**直接开始收发；
 * - false：失败，errno 已设置——调用方**不要**复用同一 fd 重试，需重建 Socket。
 *
 * ## 定位
 * Socket 层唯一的连接状态提交点：m_connected 只在这里被置真，所有上层协议依赖它判断可用性。
 * 写错会让「连接已建立」与「调用方认为失败」不一致，后续读写全部落到错误状态。
 *
 * ## 步骤
 * step1. begin_operation 固化 fd 并记录写取消代际，已取消则 ECANCELED 直接返回；
 * step2. 先记录 m_remote，保证失败后仍可 reconnect 到同一目标；
 * step3. 真调 connect(2)：立即成功即提交状态；非 EINPROGRESS/EALREADY 的错误原样失败；
 * step4. 异步进行中则按剩余预算 wait_ready，等待失败按 errno 返回；
 * step5. 就绪后用 SO_ERROR 取最终结果，非零则映射 errno 失败，否则提交 m_connected=true。
 *
 * ## 并发/失败语义
 * - 调用约束：同一 Socket 上不应并发 connect/close；m_remote/m_connected 由 m_mutex 保护。
 * - 原子性：m_connected 的写与 m_remote 的写分别持锁，SO_ERROR 读取在其后单线程完成。
 * - 失败语义：不抛异常；失败时 m_connected 保持原值（false），fd 未被关闭。
 * - 不变量：返回 true 时 SO_ERROR 为 0；返回 false 时 errno 必被设置且 m_connected 为 false。
 */
bool Socket::connect(const Address& address, Duration timeout) {
    // step1: begin_operation 固化 fd 并记录写取消代际，已取消则 ECANCELED 直接失败。
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
#if GO2CPP_DEBUG_SOCKET
    // connect 的端到端耗时（含 EINPROGRESS 等待与 SO_ERROR 查询）。每个出口
    // 都必须调用一次，保证 connects == connect_ok + 失败次数 的守恒关系。
    const auto debug_started = std::chrono::steady_clock::now();
    const auto record_connect = [fd, debug_started](int error) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - debug_started).count();
        SocketDebug::RecordConnect(fd, error, static_cast<std::uint64_t>(elapsed));
    };
#endif
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        errno = ECANCELED;
#if GO2CPP_DEBUG_SOCKET
        record_connect(ECANCELED);
#endif
        end_operation();
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // step2: 先记录 m_remote，保证失败后仍可 reconnect 到同一目标。
        m_remote = std::make_shared<UnknownAddress>(address.addr(), address.addr_len());
    }
    // step3: 真调 connect：立即成功即提交状态；非 EINPROGRESS/EALREADY 的错误原样失败。
    const int result = ::connect(ToNative(fd), address.addr(), address.addr_len());
    if (result == 0) {
        { std::lock_guard<std::mutex> lock(m_mutex); m_connected = true; }
#if GO2CPP_DEBUG_SOCKET
        record_connect(0);
#endif
        end_operation(); return true;
    }
    if (errno != EINPROGRESS && errno != EALREADY) {
#if GO2CPP_DEBUG_SOCKET
        record_connect(errno);
#endif
        end_operation(); return false;
    }
    const auto start = std::chrono::steady_clock::now();
    auto left = remaining(timeout, start);
    // step4: 异步进行中则按剩余预算等可写，等待失败按 errno 返回，不提交 m_connected。
    const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
    if (wait_error != 0) {
        errno = wait_error;
#if GO2CPP_DEBUG_SOCKET
        record_connect(wait_error);
#endif
        end_operation(); return false;
    }
    int error = 0; socklen_t length = sizeof(error);
    // step5: 就绪后用 SO_ERROR 取最终结果；非零即失败，否则才提交 m_connected=true。
    if (::getsockopt(ToNative(fd), SOL_SOCKET, SO_ERROR, &error, &length) != 0 ||
        error != 0) {
        if (error) errno = error;
#if GO2CPP_DEBUG_SOCKET
        record_connect(error != 0 ? error : errno);
#endif
        end_operation();
        return false;
    }
    { std::lock_guard<std::mutex> lock(m_mutex); m_connected = true; }
#if GO2CPP_DEBUG_SOCKET
    record_connect(0);
#endif
    end_operation(); return true;
}
bool Socket::reconnect(Duration timeout) {
    AddressPtr remote;
    { std::lock_guard<std::mutex> lock(m_mutex); remote = m_remote; m_connected = false; }
    if (!remote) return false;
    return connect(*remote, timeout);
}
bool Socket::close() noexcept {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_fd < 0) return true;
    if (m_closing) {
        lock.unlock();
        return wait_close_state(true);
    }
    const std::intptr_t fd = m_fd;
    m_closing = true;
    m_closing_flag.store(true, std::memory_order_release);
    ++m_generation;
    const bool owner = m_owner;
    lock.unlock();
    io::IOManager::NotifyCloseAll(fd);
    if (!wait_close_state(false)) {
        // 调度器已停止或 Fiber 无法 park 时，不占用 carrier 等待；最终关闭
        // 责任交给最后一个在途操作。若它已结束，则当前线程会完成关闭。
        {
            std::lock_guard<std::mutex> pending_lock(m_mutex);
            m_close_pending = true;
        }
        finalize_deferred_close();
        return false;
    }
    lock.lock();
    m_fd = -1; m_connected = false;
    m_fd_fast.store(-1, std::memory_order_release);
    lock.unlock();
    FdManager::instance().erase(fd);
    m_operation_condition.notify_all();
#if GO2CPP_SOCKET_OBSERVER
    // 必须在 ::close(fd) 之前：fd 仍指向本 socket，观察者可用 inode 校验。
    NotifySocketObserver(fd, kSocketObserverClosed);
#endif
    // Socket 视角的生命周期在这里结束；owner=false 时 fd 已交还调用方，但本
    // 对象不再跟踪它，归档后 Snapshot/Events 仍可读到最后状态。
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordClose(fd));
    return !owner || CloseNative(fd);
}
bool Socket::shutdown(int how) noexcept {
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    const bool result = ::shutdown(ToNative(fd), how) == 0;
    end_operation(); return result;
}

/**
 * @brief 等 socket 在指定方向上可读/可写，同时响应取消与关闭。
 * @param fd 已通过 `begin_operation` 固定住的文件描述符。
 * @param event 等待方向（`kRead` / `kWrite`）。
 * @param timeout 最长等待时长；`Duration::max()` 表示无限。
 * @param cancel_generation 发起等待时记下的取消代号；当前代号变了就说明
 *        本方向被取消过。
 * @return 0 表示就绪；否则返回 errno（`ECANCELED` / `ETIMEDOUT` / 系统错误）。
 *
 * ## 定位
 *
 * `Socket` 的 `send_impl` / `recv_impl` / `connect` 在真正的 syscall 返回
 * `EAGAIN` 之后都调用它来等待下一次就绪。它是 **socket 层与 IO 层之间的
 * 唯一等待入口**：三种等待策略（专用 waiter / IOManager / 原生 poll）在这里分派。
 *
 * ## 步骤
 *
 * step1. 构造 `cancelled()` 谓词：比较当前方向代号与 `cancel_generation`，
 *        不一致即视为已取消；
 * step2. 取 `m_waiter` 并做三项前置检查：fd 无效 → `EBADF`；已取消 →
 *        `ECANCELED`；正在关闭 → `ECANCELED`（关闭优先于等待）；
 * step3. **有专用 waiter**（例如 TLS/自定义传输）：交给它等待，返回前再查一次
 *        取消；
 * step4. **有 IOManager**（受管 Fiber）：以 **100ms 为片上界**循环调用
 *        `manager->wait_for()`；每片结束后重查取消/关闭/总超时。分片是为了
 *        让 `close()` 能在有限时间内打断一个无限期等待；
 * step5. **普通线程 / 裸 Scheduler Fiber**（无 IOManager，拿不到 park 与
 *        取消通知）：同样以 100ms 为片上界调 `poll_wait()`，每片之间检查
 *        取消与关闭。整个循环包在 `BlockingRegion` 内——裸 Fiber 的 poll
 *        会独占 M，必须让 sysmon 看得见，才能在长阻塞时解绑 P 并补 M。
 *
 * ## 并发/失败语义
 *
 * - **取消优先级最高**：任何路径返回前都重查 `cancelled()`，因此「等待期间
 *   被取消」不会被误报成「已就绪」；
 * - **关闭优先于超时**：`is_closing()` 的检查在超时判定之前，避免把
 *   「对端已关闭」误报成 `ETIMEDOUT`；
 * - **分片不是忙等**：每片仍由内核阻塞（`wait_for` / `poll`），只是把
 *   「无限期等待」切成可被取消打断的片段；
 * - **`timeout` 的剩余时间必须按 `started` 计算**，不能每片重新用原始
 *   `timeout`，否则总等待时间会随片数放大；
 * - `Duration::max()` 表示无限，分片逻辑里要单独判断（`max > 100ms` 成立，
 *   但剩余时间计算不能用 `max - elapsed`）；
 * - 本函数**不改 `m_fd`**，fd 的生命周期由调用方的 `begin_operation` /
 *   `end_operation` 保证。
 */
int Socket::wait_ready(std::intptr_t fd, io::IOEvent event, Duration timeout,
                       std::uint64_t cancel_generation) {
    // step1: 构造取消谓词——比较「当前代号」与「发起等待时的代号」。
    const auto cancelled = [this, event, cancel_generation] {
        const auto current = event == io::IOEvent::kRead
                                 ? m_read_cancel_generation.load(std::memory_order_acquire)
                                 : m_write_cancel_generation.load(std::memory_order_acquire);
        return current != cancel_generation;
    };
    std::shared_ptr<SocketWaiter> waiter;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        waiter = m_waiter;
    }
    // step2: 三项前置检查——fd 无效 / 已取消 / 正在关闭（关闭优先于等待）。
    if (fd < 0) { errno = EBADF; return EBADF; }
    if (cancelled()) { errno = ECANCELED; return ECANCELED; }
    if (is_closing()) { errno = ECANCELED; return ECANCELED; }
    // step3: 有专用 waiter 就交给它（返回前再查一次取消）。
    if (waiter) {
        const int result = waiter->wait(fd, event, timeout);
        if (cancelled()) { errno = ECANCELED; return ECANCELED; }
        if (result != 0) errno = result;
        return result;
    }
    // step4: 受管 Fiber——按 100ms 分片循环 wait_for，让 close() 能打断无限等待。
    if (auto* manager = io::IOManager::current()) {
        const auto started = std::chrono::steady_clock::now();
        for (;;) {
            auto result = manager->wait_for(
                fd, event, timeout == Duration::max() || timeout > Duration(100)
                        ? Duration(100)
                        : timeout);
            // park 返回后必须重新检查取消/关闭/超时：Fiber 可能已经迁移到
            // 另一个 OS 线程，errno 也随之变成那个线程的 TLS 副本，不能
            // 沿用 park 前的 errno，也不能只看 wait_for 的 status。每个返回
            // 点都在当前线程重新写 errno，并把错误码显式返回给上层。
            if (cancelled()) { errno = ECANCELED; return ECANCELED; }
            if (result.ready()) return 0;
            if (is_closing()) { errno = ECANCELED; return ECANCELED; }
            if (result.status == io::WaitStatus::kClosed) {
                errno = EBADF;
                return EBADF;
            }
            if (result.status != io::WaitStatus::kTimeout) {
                const int error =
                    result.system_error != 0 ? result.system_error : ECANCELED;
                errno = error;
                return error;
            }
            if (timeout != Duration::max() && remaining(timeout, started).count() == 0) {
                errno = ETIMEDOUT;
                return ETIMEDOUT;
            }
        }
    }
    // step5: 普通线程 / 裸 Scheduler Fiber——同样按 100ms 分片 poll，但
    // 拿不到取消通知，只能靠 is_closing() 退出。每片仍由内核阻塞，不会
    // 忙等待。
    // H-01：裸 Scheduler（全局 go() 未挂 IOManager）里的 Fiber 没有 park
    // 点，poll 会独占当前 OS 线程；没有 BlockingRegion 时 sysmon 完全看不到
    // 这段阻塞，既不会解绑 P 也不会补 M，一个 recv 就能把整个 P 卡死。
    // 这里显式声明阻塞区：enter 把 M 置 kBlocking、blocking_workers +1，
    // sysmon 超过 long_syscall_threshold（默认 50ms）即可解绑 P 并申请替代
    // M，排队的 G 才能继续运行。普通 OS 线程（current_task() 为空）上构造
    // region 是 no-op，不引入额外语义。
    // Duration::max() 的「无限」语义不会原样交给 poll(-1)：循环固定按
    // 100ms 分片，既保证 close() 能在有限时间内打断，又长于 sysmon 的默认
    // 阈值，因此即使默认无限等待也始终可被观测。region 覆盖整个循环且不跨
    // Fiber park/yield，满足 BlockingRegion 的使用约束。
    std::optional<go2cpp::BlockingRegion> blocking_region;
    if (go2cpp::Scheduler::current_task() != nullptr) {
        blocking_region.emplace();
    }
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        Duration slice = timeout;
        if (slice == Duration::max() || slice > Duration(100)) slice = Duration(100);
        const int result = poll_wait(fd, event == io::IOEvent::kRead ? POLLIN : POLLOUT, slice);
        if (cancelled()) { errno = ECANCELED; return ECANCELED; }
        if (result != ETIMEDOUT) {
            if (result != 0) errno = result;
            return result;
        }
        if (is_closing()) { errno = ECANCELED; return ECANCELED; }
        if (timeout != Duration::max() && remaining(timeout, started).count() == 0) {
            errno = ETIMEDOUT;
            return ETIMEDOUT;
        }
    }
}
bool Socket::wait_or_retry(std::intptr_t fd, io::IOEvent event, Duration& left,
                           std::chrono::steady_clock::time_point started,
                           std::uint64_t cancel_generation) {
    left = remaining(left, started);
    if (left.count() == 0 && left != Duration::max()) { errno = ETIMEDOUT; return false; }
    const int error = wait_ready(fd, event, left, cancel_generation);
    if (error != 0) { errno = error; return false; }
    left = remaining(left, started); return true;
}
SocketResult Socket::send_impl(std::intptr_t fd, const msghdr* message, int flags,
                               Duration timeout, std::uint64_t cancel_generation) {
    // timeout == max（默认）时 remaining() 直接返回 timeout、不读起点，
    // 因此不必为每包付一次 vDSO 时钟调用（实测 ~18 ns）。
    const auto start = timeout == Duration::max()
        ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now();
    for (;;) {
        if (is_closing() || m_write_cancel_generation.load(std::memory_order_acquire) !=
                                cancel_generation) return {-1, ECANCELED};
        const ssize_t count = ::sendmsg(ToNative(fd), message, flags | MSG_NOSIGNAL);
        if (count >= 0) return {count, 0};
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return {-1, errno};
        // 等待错误只能用返回值传递。Fiber 在 wait_for 里 park 后可能迁移到
        // 另一个 OS 线程，errno 也随之换成那个线程的 TLS 副本；GCC 还会把
        // 同一个 __errno_location() 指针缓存在寄存器里跨调用复用，导致恢复
        // 后读到 park 前的旧值（0 或 EAGAIN），把真实超时/取消吞掉。
        auto left = remaining(timeout, start);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
}

SocketResult Socket::recv_impl(std::intptr_t fd, msghdr* message, int flags,
                              Duration timeout,
                               std::uint64_t cancel_generation) {
    // timeout == max（默认）时 remaining() 直接返回 timeout、不读起点，
    // 因此不必为每包付一次 vDSO 时钟调用（实测 ~18 ns）。
    const auto start = timeout == Duration::max()
        ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now();
    for (;;) {
        if (is_closing() || m_read_cancel_generation.load(std::memory_order_acquire) !=
                                cancel_generation) return {-1, ECANCELED};
        const ssize_t count = ::recvmsg(ToNative(fd), message, flags);
        if (count >= 0) return {count, 0};
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return {-1, errno};
        // 等待错误只能用返回值传递。Fiber 在 wait_for 里 park 后可能迁移到
        // 另一个 OS 线程，errno 也随之换成那个线程的 TLS 副本；GCC 还会把
        // 同一个 __errno_location() 指针缓存在寄存器里跨调用复用，导致恢复
        // 后读到 park 前的旧值（0 或 EAGAIN），把真实超时/取消吞掉。
        auto left = remaining(timeout, start);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kRead, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
}
SocketResult Socket::send(const void* data, std::size_t length, int flags, Duration timeout) {
    iovec vector{const_cast<void*>(data), length}; return sendv(&vector, 1, flags, timeout);
}
SocketResult Socket::recv(void* data, std::size_t length, int flags, Duration timeout) {
    iovec vector{data, length}; return recvv(&vector, 1, flags, timeout);
}
SocketResult Socket::sendv(const iovec* buffers, std::size_t count, int flags, Duration timeout) {
    // H-02 的负数分支：文档承诺「负数非法返回 EINVAL」，但 remaining() 会把
    // 负数当成「预算已耗尽」变成 ETIMEDOUT——必须在这里先拦，不能靠下游。
    if (timeout.count() < 0) return {-1, EINVAL};
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return {-1, errno};
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    msghdr message{}; message.msg_iov = const_cast<iovec*>(buffers); message.msg_iovlen = count;
    Duration effective = timeout;
    if (effective == Duration::max()) effective = send_timeout();
    const auto result = send_impl(fd, &message, flags, effective, cancel_generation);
    // 一次用户调用记一条事件：partial 重试已在 send_impl 内部完成，不重复计数。
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordWrite(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0,
        result.error));
    end_operation();
    return result;
}
SocketResult Socket::SendAll(const void* data, std::size_t length, int flags,
                             Duration timeout) {
    // step1: 空写与非法长度在进入系统调用前拦掉，避免无意义的重试。
    if (length == 0) return {0, 0};
    if (data == nullptr) return {-1, EINVAL};
    if (length > static_cast<std::size_t>(SSIZE_MAX)) return {-1, EINVAL};
    if (timeout.count() < 0) return {-1, EINVAL};
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1;
    if (!begin_operation(fd)) return {-1, errno};
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    // step2: 整个循环共用一份总预算。Duration::max() 仍表示采用 send 超时
    // 配置（默认无限），由 send_impl 的 100ms 分片保证 close() 可打断。
    Duration effective = timeout;
    if (effective == Duration::max()) effective = send_timeout();
    const auto started = std::chrono::steady_clock::now();
    std::size_t total = 0;
    SocketResult result{0, 0};
    while (total < length) {
        if (is_closing() ||
            m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            result = total > 0 ? SocketResult{static_cast<ssize_t>(total), ECANCELED}
                               : SocketResult{-1, ECANCELED};
            break;
        }
        // step3: 每轮只把「总预算的剩余量」交给单次 send_impl；send_impl
        // 内部等待可写时也用这份剩余量，因此总超时不会被每轮重置。
        const auto left = remaining(effective, started);
        if (left.count() == 0 && left != Duration::max()) {
            result = total > 0 ? SocketResult{static_cast<ssize_t>(total), ETIMEDOUT}
                               : SocketResult{-1, ETIMEDOUT};
            break;
        }
        // step4: 从句柄偏移推进，只发送尚未确认的尾部。
        iovec vector{
            const_cast<std::uint8_t*>(static_cast<const std::uint8_t*>(data)) + total,
            length - total};
        msghdr message{};
        message.msg_iov = &vector;
        message.msg_iovlen = 1;
        const auto sent = send_impl(fd, &message, flags, left, cancel_generation);
        if (!sent.ok()) {
            // step5: 失败保留进度：transferred 为已进入内核的字节数，调用方
            // 只能从 data + transferred 续传；零进展返回 -1。
            result = total > 0 ? SocketResult{static_cast<ssize_t>(total), sent.error}
                               : SocketResult{-1, sent.error};
            break;
        }
        // step6: 非空缓冲区的单次 sendmsg 返回 0 属于异常且无进展；继续
        // 循环会原地空转，按 EPIPE 上报（对端已不再接收）。
        if (sent.transferred == 0) {
            result = total > 0 ? SocketResult{static_cast<ssize_t>(total), EPIPE}
                               : SocketResult{-1, EPIPE};
            break;
        }
        total += static_cast<std::size_t>(sent.transferred);
        result = {static_cast<ssize_t>(total), 0};
    }
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordWrite(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0,
        result.error));
    end_operation();
    return result;
}
SocketResult Socket::recvv(iovec* buffers, std::size_t count, int flags, Duration timeout) {
    // 同 sendv：recv 文档的三态承诺「负数 -> EINVAL」必须在这里兑现，否则
    // 负数会被 remaining() 降级成 ETIMEDOUT（数据就绪时甚至直接成功）。
    if (timeout.count() < 0) return {-1, EINVAL};
    const auto cancel_generation = m_read_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return {-1, errno};
    if (m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    msghdr message{}; message.msg_iov = buffers; message.msg_iovlen = count;
    Duration effective = timeout;
    if (effective == Duration::max()) effective = recv_timeout();
    const auto result = recv_impl(fd, &message, flags, effective, cancel_generation);
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordRead(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0,
        result.error));
    end_operation();
    return result;
}
SocketResult Socket::send_to(const void* data, std::size_t length, const Address& to, int flags, Duration timeout) {
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return {-1, errno};
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    iovec vector{const_cast<void*>(data), length}; msghdr message{}; message.msg_name = const_cast<sockaddr*>(to.addr());
    message.msg_namelen = to.addr_len(); message.msg_iov = &vector; message.msg_iovlen = 1;
    Duration effective = timeout;
    if (effective == Duration::max()) effective = send_timeout();
    const auto result = send_impl(fd, &message, flags, effective, cancel_generation);
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordWrite(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0,
        result.error));
    end_operation();
    return result;
}
SocketResult Socket::recv_from(void* data, std::size_t length, AddressPtr& from, int flags, Duration timeout) {
    const auto cancel_generation = m_read_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return {-1, errno};
    if (m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    iovec vector{data, length}; sockaddr_storage storage{}; msghdr message{}; message.msg_name = &storage;
    message.msg_namelen = sizeof(storage); message.msg_iov = &vector; message.msg_iovlen = 1;
    Duration effective = timeout;
    if (effective == Duration::max()) effective = recv_timeout();
    auto result = recv_impl(fd, &message, flags, effective, cancel_generation);
    if (result.ok()) from = Address::Create(reinterpret_cast<sockaddr*>(&storage), message.msg_namelen);
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordRead(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0,
        result.error));
    end_operation();
    return result;
}
// ---------------------------------------------------------------------------
// 批量收发与零拷贝
// ---------------------------------------------------------------------------
// 设计要点（为什么这样写）：
// 1. 批量 API 复用单包路径的等待/取消/关闭协议：先 begin_operation 固定 fd，
//    再按 cancel_generation 检查代际，EAGAIN 时交给 wait_ready 统一处理
//    Fiber park / poll 分片，因此批量与单包的超时、取消、关闭语义一致。
// 2. recvmmsg/sendmmsg 都是「一次系统调用处理 vlen 条消息」。批量接收采用
//    非阻塞语义：有多少收多少，不为了凑满 count 而二次等待——高负载下内核
//    队列本身就有多个包，低负载时等待下一个包只会放大延迟。
// 3. 每个槽位自带 iovec 与 sockaddr_storage，不复用共享缓冲；mmsghdr 数组
//    按调用长度分配一次，循环内只重置长度字段（recvmmsg 会回写 msg_len /
//    msg_namelen，必须每轮重置）。
// 4. sendmmsg 部分成功时直接返回已发送条数，不重试剩余部分：重试会把
//    已经进入内核的数据报再发一遍。调用方按 transferred 自行推进。
// 5. sendfile 只处理「输出端是 socket」的场景，数据不经过用户态缓冲区。
//    中途错误返回已发送字节数（文件偏移已被内核推进），避免调用方重复发送。

SocketResult Socket::recv_batch(RecvBatchEntry* entries, std::size_t count, int flags,
                                Duration timeout) {
    if (entries == nullptr || count == 0 || count > kMaxBatch) return {-1, EINVAL};
    for (std::size_t index = 0; index < count; ++index) {
        if (entries[index].data == nullptr || entries[index].capacity == 0) {
            return {-1, EINVAL};
        }
    }
    const auto cancel_generation = m_read_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1;
    if (!begin_operation(fd)) return {-1, errno};
    if (m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    Duration effective = timeout;
    if (effective == Duration::max()) effective = recv_timeout();
    const auto result =
        recv_batch_impl(fd, entries, count, flags, effective, cancel_generation);
    // 调试记录仍按字节统计：批量只是减少系统调用次数，不改变「读了多少字节」。
    std::uint64_t bytes = 0;
    if (result.ok()) {
        for (ssize_t index = 0; index < result.transferred; ++index) {
            bytes += entries[index].received;
        }
    }
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordRead(fd, bytes, result.error));
    end_operation();
    return result;
}

SocketResult Socket::recv_batch_impl(std::intptr_t fd, RecvBatchEntry* entries,
                                    std::size_t count, int flags, Duration timeout,
                                     std::uint64_t cancel_generation) {
    const auto started = std::chrono::steady_clock::now();
    std::vector<iovec> vectors(count);
    std::vector<mmsghdr> messages(count);
    for (;;) {
        if (is_closing() ||
            m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return {-1, ECANCELED};
        }
        for (std::size_t index = 0; index < count; ++index) {
            vectors[index].iov_base = entries[index].data;
            vectors[index].iov_len = entries[index].capacity;
            std::memset(&messages[index], 0, sizeof(messages[index]));
            messages[index].msg_hdr.msg_name = &entries[index].from;
            messages[index].msg_hdr.msg_namelen = sizeof(sockaddr_storage);
            messages[index].msg_hdr.msg_iov = &vectors[index];
            messages[index].msg_hdr.msg_iovlen = 1;
        }
        const int received =
            ::recvmmsg(ToNative(fd), messages.data(), static_cast<unsigned int>(count),
                       flags | MSG_DONTWAIT, nullptr);
        if (received > 0) {
            for (int index = 0; index < received; ++index) {
                entries[index].received = messages[index].msg_len;
                entries[index].from_length = messages[index].msg_hdr.msg_namelen;
            }
            return {received, 0};
        }
        if (received == 0) return {0, 0};
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return {-1, errno};
        auto left = remaining(timeout, started);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kRead, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
}

SocketResult Socket::send_batch(const SendBatchEntry* entries, std::size_t count, int flags,
                                Duration timeout) {
    if (entries == nullptr || count == 0 || count > kMaxBatch) return {-1, EINVAL};
    for (std::size_t index = 0; index < count; ++index) {
        if (entries[index].data == nullptr) return {-1, EINVAL};
    }
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1;
    if (!begin_operation(fd)) return {-1, errno};
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    Duration effective = timeout;
    if (effective == Duration::max()) effective = send_timeout();
    const auto result =
        send_batch_impl(fd, entries, count, flags, effective, cancel_generation);
    std::uint64_t bytes = 0;
    if (result.ok()) {
        for (ssize_t index = 0; index < result.transferred; ++index) {
            bytes += entries[index].length;
        }
    }
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordWrite(fd, bytes, result.error));
    end_operation();
    return result;
}

SocketResult Socket::send_batch_impl(std::intptr_t fd, const SendBatchEntry* entries,
                                    std::size_t count, int flags, Duration timeout,
                                     std::uint64_t cancel_generation) {
    const auto started = std::chrono::steady_clock::now();
    std::vector<iovec> vectors(count);
    std::vector<mmsghdr> messages(count);
    for (;;) {
        if (is_closing() ||
            m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return {-1, ECANCELED};
        }
        for (std::size_t index = 0; index < count; ++index) {
            vectors[index].iov_base = const_cast<void*>(entries[index].data);
            vectors[index].iov_len = entries[index].length;
            std::memset(&messages[index], 0, sizeof(messages[index]));
            messages[index].msg_hdr.msg_name = const_cast<sockaddr*>(entries[index].to);
            messages[index].msg_hdr.msg_namelen = entries[index].to != nullptr
                                                      ? entries[index].to_length
                                                      : 0;
            messages[index].msg_hdr.msg_iov = &vectors[index];
            messages[index].msg_hdr.msg_iovlen = 1;
        }
        const int sent = ::sendmmsg(ToNative(fd), messages.data(),
                                    static_cast<unsigned int>(count),
                                    flags | MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent >= 0) return {sent, 0};
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return {-1, errno};
        auto left = remaining(timeout, started);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
}

SocketResult Socket::send_file(std::intptr_t in_fd, off_t* offset, std::size_t count,
                               Duration timeout) {
    if (in_fd < 0) return {-1, EBADF};
    // 文件传输可能持续很久，整段调用都在屏蔽 SIGPIPE 的作用域内。
    ScopedSigpipeBlock sigpipe_block;
    if (count == 0) return {0, 0};
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    std::intptr_t fd = -1;
    if (!begin_operation(fd)) return {-1, errno};
    if (m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        end_operation();
        return {-1, ECANCELED};
    }
    Duration effective = timeout;
    if (effective == Duration::max()) effective = send_timeout();
    const auto result =
        send_file_impl(fd, in_fd, offset, count, effective, cancel_generation);
    GO2CPP_SOCKET_DEBUG_RECORD(SocketDebug::RecordWrite(
        fd, result.ok() ? static_cast<std::uint64_t>(result.transferred) : 0, result.error));
    end_operation();
    return result;
}

SocketResult Socket::send_file_impl(std::intptr_t fd, std::intptr_t in_fd, off_t* offset,
                                   std::size_t count, Duration timeout,
                                   std::uint64_t cancel_generation) {
    const auto started = std::chrono::steady_clock::now();
    std::size_t total = 0;
    while (total < count) {
        if (is_closing() ||
            m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, ECANCELED};
        }
        // count 参数是 size_t；sendfile 内部按页拆分，一次调用即可传剩余全部。
        const ssize_t sent = ::sendfile(ToNative(fd), ToNative(in_fd), offset,
                                       count - total);
        if (sent > 0) {
            total += static_cast<std::size_t>(sent);
            continue;
        }
        // 返回 0 表示文件已 EOF（或 offset 已到末尾），不是错误。
        if (sent == 0) return {static_cast<ssize_t>(total), 0};
        if (errno == EINTR) continue;
        // 中途出错时保留已发送进度：文件偏移已由内核推进，调用方不能重发。
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, errno};
        }
        auto left = remaining(timeout, started);
        if (left.count() == 0 && left != Duration::max()) {
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, ETIMEDOUT};
        }
        const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
        if (wait_error != 0) {
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, wait_error};
        }
    }
    return {static_cast<ssize_t>(total), 0};
}

AddressPtr Socket::local_address() const {
    std::intptr_t fd = -1;
    if (!const_cast<Socket*>(this)->begin_operation(fd)) return {};
    sockaddr_storage storage{}; socklen_t length = sizeof(storage);
    const bool ok =
        ::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length) == 0;
    const auto address = ok ? Address::Create(reinterpret_cast<sockaddr*>(&storage), length) : AddressPtr{};
    const_cast<Socket*>(this)->end_operation();
    return address;
}
AddressPtr Socket::remote_address() const {
    std::intptr_t fd = -1;
    if (!const_cast<Socket*>(this)->begin_operation(fd)) return {};
    sockaddr_storage storage{}; socklen_t length = sizeof(storage);
    const bool ok =
        ::getpeername(ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length) == 0;
    const auto address = ok ? Address::Create(reinterpret_cast<sockaddr*>(&storage), length) : AddressPtr{};
    const_cast<Socket*>(this)->end_operation();
    return address;
}
bool Socket::set_recv_timeout(Duration timeout) {
    // H-02：0 是「预算已耗尽」而不是「不限」。拒绝 0，逼调用方显式选择
    // clear_recv_timeout()（= max = 无限），避免把 POSIX/Go 的 0=清除习惯
    // 带进来后得到「每次读立即 ETIMEDOUT」的秒断。
    if (timeout.count() <= 0) return false;
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    m_recv_timeout.store(timeout.count(), std::memory_order_relaxed);
    FdManager::instance().set_timeout(fd, true, timeout);
    end_operation();
    return true;
}
bool Socket::set_send_timeout(Duration timeout) {
    // H-02：同 set_recv_timeout，0 与负数都拒绝；清除用 clear_send_timeout()。
    if (timeout.count() <= 0) return false;
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    m_send_timeout.store(timeout.count(), std::memory_order_relaxed);
    FdManager::instance().set_timeout(fd, false, timeout);
    end_operation();
    return true;
}
bool Socket::set_option(int level, int option, const void* value, socklen_t length) {
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    const bool result = ::setsockopt(ToNative(fd), level, option, value, length) == 0;
    end_operation(); return result;
}
bool Socket::get_option(int level, int option, void* value, socklen_t* length) const {
    std::intptr_t fd = -1; if (!const_cast<Socket*>(this)->begin_operation(fd)) return false;
    const bool result = ::getsockopt(ToNative(fd), level, option, value, length) == 0;
    const_cast<Socket*>(this)->end_operation(); return result;
}
// 发布读取消代际，并尽可能通知当前线程的 IOManager；代际检查覆盖跨线程调用。
bool Socket::cancel_read() noexcept {
    m_read_cancel_generation.fetch_add(1, std::memory_order_acq_rel);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    auto* manager = io::IOManager::current();
    if (manager) {
        (void)manager->cancel(fd, io::IOEvent::kRead);
    }
    end_operation();
    return true;
}
// 发布写取消代际，并尽可能通知当前线程的 IOManager；没有 IOManager 时由分片等待退出。
bool Socket::cancel_write() noexcept {
    m_write_cancel_generation.fetch_add(1, std::memory_order_acq_rel);
    std::intptr_t fd = -1; if (!begin_operation(fd)) return false;
    auto* manager = io::IOManager::current();
    if (manager) {
        (void)manager->cancel(fd, io::IOEvent::kWrite);
    }
    end_operation();
    return true;
}

SocketStream::SocketStream(Socket::Ptr socket, bool owner) : m_socket(std::move(socket)), m_owner(owner) {}
SocketStream::~SocketStream() { if (m_owner) close(); }
ssize_t SocketStream::read(void* data, std::size_t length) { auto result = m_socket ? m_socket->recv(data, length) : SocketResult{-1, EBADF}; return result.ok() ? result.transferred : -result.error; }
ssize_t SocketStream::write(const void* data, std::size_t length) { auto result = m_socket ? m_socket->send(data, length) : SocketResult{-1, EBADF}; return result.ok() ? result.transferred : -result.error; }
ssize_t SocketStream::readv(iovec* buffers, std::size_t count) { auto result = m_socket ? m_socket->recvv(buffers, count) : SocketResult{-1, EBADF}; return result.ok() ? result.transferred : -result.error; }
ssize_t SocketStream::writev(const iovec* buffers, std::size_t count) { auto result = m_socket ? m_socket->sendv(buffers, count) : SocketResult{-1, EBADF}; return result.ok() ? result.transferred : -result.error; }
bool SocketStream::write_all(const void* data, std::size_t length) { const auto* bytes = static_cast<const std::uint8_t*>(data); while (length) { const auto result = write(bytes, length); if (result <= 0) return false; bytes += result; length -= static_cast<std::size_t>(result); } return true; }
bool SocketStream::close() noexcept { return m_socket ? m_socket->close() : true; }
bool SocketStream::connected() const noexcept { return m_socket && m_socket->connected(); }

AddressPtr ResolveTCPAddr(const std::string& host, std::uint16_t port, int family) {
    return Address::LookupAny(host + ":" + std::to_string(port), family, SOCK_STREAM, IPPROTO_TCP);
}
AddressPtr ResolveUDPAddr(const std::string& host, std::uint16_t port, int family) {
    return Address::LookupAny(host + ":" + std::to_string(port), family, SOCK_DGRAM, IPPROTO_UDP);
}
Socket::Ptr DialTCP(const std::string& host, std::uint16_t port, Socket::Duration timeout) {
    auto address = ResolveTCPAddr(host, port); if (!address) return {};
    auto socket = Socket::CreateTCP(address->family()); return socket && socket->connect(*address, timeout) ? socket : Socket::Ptr{};
}
Socket::Ptr DialUDP(const std::string& host, std::uint16_t port, Socket::Duration timeout) {
    auto address = ResolveUDPAddr(host, port); if (!address) return {};
    auto socket = Socket::CreateUDP(address->family()); if (!socket || !socket->connect(*address, timeout)) return {}; return socket;
}
Socket::Ptr ListenTCP(const std::string& host, std::uint16_t port, int backlog) {
    auto address = ResolveTCPAddr(host, port); if (!address) return {};
    auto socket = Socket::CreateTCP(address->family()); if (!socket) return {};
    // 已知跨模块冲突：`platform::SetReuseAddr` 的形参仍是 int（platform 层已定稿，
    // 本轮不越权修改）。Windows 上这里会截断 64 位 SOCKET —— 已上报父 agent，
    // platform 层改 std::intptr_t 后此行即可去掉显式转换。
    (void)go2cpp::platform::SetReuseAddr(static_cast<int>(socket->fd()));
    return socket->bind(*address) && socket->listen(backlog) ? socket : Socket::Ptr{};
}
Socket::Ptr ListenUDP(const std::string& host, std::uint16_t port) {
    auto address = ResolveUDPAddr(host, port); if (!address) return {};
    auto socket = Socket::CreateUDP(address->family()); return socket && socket->bind(*address) ? socket : Socket::Ptr{};
}

}  // namespace go2cpp::net
