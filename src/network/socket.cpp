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

// 内部头（不进公开 include/）：进程级 Winsock 初始化的唯一入口。
#include "winsock_init.hpp"
#if defined(_WIN32)
#include <io.h>
#endif

#include "go2cpp/fiber.hpp"
#include "go2cpp/log.hpp"

#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/last_error.hpp"
#include <cerrno>
#include <fcntl.h>
#if defined(__linux__)
#include <pthread.h>
#include <signal.h>
#include <sys/sendfile.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/ioctl.h>
#endif
#include <algorithm>
#include <atomic>
#include <mutex>

// MSVC 的 <climits> 不提供 POSIX 的 SSIZE_MAX（发送长度上限校验用）。
// 取有符号最大值的位模式，与 Linux 上 ssizet 的 MAX 等价。
#ifndef SSIZE_MAX
#define SSIZE_MAX (static_cast<ssize_t>(SIZE_MAX >> 1))
#endif
#include <cstdint>
#include <cstring>
#include <climits>
#include <optional>
#include <vector>

#include "go2cpp/platform/socket_option.hpp"
namespace go2cpp::net {

// ---------------------------------------------------------------------------
// Winsock 进程级初始化：唯一实现点（契约见 winsock_init.hpp）。
// ---------------------------------------------------------------------------
#if defined(_WIN32)
namespace {
std::once_flag g_winsock_once;
std::atomic<bool> g_winsock_ready{false};
std::atomic<int> g_winsock_error{0};
}  // namespace
#endif

/**
 * @brief 保证当前进程已完成 WSAStartup（详见 winsock_init.hpp）。
 *
 * ## 定位
 * Windows 上所有原生 Winsock 入口（socket/getaddrinfo/WSAPoll）的共同前置条件；
 * 漏调一处就会出现 10093（WSANOTINITIALISED），且调用点通常只看到「失败」。
 *
 * ## 步骤
 * step1. `std::call_once` 内调用一次 `WSAStartup(2.2)`，成功/失败均发布；
 * step2. 成功后直接返回；失败时把错误码同时写入 `errno` 与 `WSAGetLastError()`，
 *        让调用方两种错误读取方式都能拿到同一个原因。
 *
 * ## 并发/失败语义
 * - 线程安全：`std::call_once` 是唯一同步点；失败后不重试；
 * - 不配对 `WSACleanup`：引用计数归零会让其他仍在用的 socket 变回 10093；
 * - noexcept：失败只通过返回值报告。
 */
bool EnsureWinsock() noexcept {
#if defined(_WIN32)
    // step1: 只初始化一次；失败也发布，避免每次调用都重试 WSAStartup。
    std::call_once(g_winsock_once, [] {
        WSADATA data{};
        const int result = ::WSAStartup(MAKEWORD(2, 2), &data);
        g_winsock_error.store(result, std::memory_order_release);
        g_winsock_ready.store(result == 0, std::memory_order_release);
    });
    // step2: 成功直接返回；失败统一错误码（errno 与 WSAGetLastError 一致）。
    if (g_winsock_ready.load(std::memory_order_acquire)) {
        return true;
    }
    const int error = g_winsock_error.load(std::memory_order_acquire);
    errno = error;
    ::WSASetLastError(error);
    return false;
#else
    return true;
#endif
}

namespace {
// ---------------------------------------------------------------------------
// 原生句柄边界
// ---------------------------------------------------------------------------
// 句柄类型与「内部类型 ↔ 原生类型」的转换统一由 `platform/net_types.hpp`
// 提供：`SocketHandle` 是平台原生宽度的句柄（Windows `SOCKET` 为 64 位
// `UINT_PTR`，POSIX 为 `int`）；有效性一律用 `IsValidSocket` 判定，无效值
// 一律用 `kInvalidSocket`。这里只保留**关闭动作**的分派：Linux `close`、
// Windows `closesocket`。
/// @brief 关闭原生 socket 句柄（Linux `close` / Windows `closesocket`）。
/// @param handle [in] 要关闭的句柄；调用方保证 `IsValidSocket(handle)`。
/// @return true=关闭成功；false=失败（errno/WSAGetLastError 已设置）。
inline bool CloseNative(SocketHandle handle) noexcept {
#if defined(_WIN32)
    return ::closesocket(ToNative(handle)) == 0;
#else
    return ::close(ToNative(handle)) == 0;
#endif
}

/// @brief 监听 socket 的地址复用设置，句柄类型全程为 SocketHandle。
/// @details 不复用 `platform::SetReuseAddr(int)`：它的形参仍是 int，Windows
///          上会把 64 位 SOCKET 截断成错误句柄（`WSAENOTSOCK`，甚至改到别的
///          socket 上）。platform 层本轮不在改动范围内，因此这里按同一平台
///          语义就地实现：Windows 用 SO_EXCLUSIVEADDRUSE + SO_LINGER{1,0}
///          （与 platform 实现一致，避免 SO_REUSEADDR 的端口劫持），Linux 用
///          SO_REUSEADDR。
/// @param fd [in] 已创建的 socket；不可为 kInvalidSocket。
/// @return true=设置成功；false=失败（错误码在 errno / WSAGetLastError）。
bool SetReuseAddrForListen(SocketHandle fd) noexcept {
#if defined(_WIN32)
    BOOL exclusive = TRUE;
    if (::setsockopt(ToNative(fd), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive),
                     sizeof(exclusive)) != 0) {
        return false;
    }
    struct linger linger_option {};
    linger_option.l_onoff = 1;
    linger_option.l_linger = 0;
    return ::setsockopt(ToNative(fd), SOL_SOCKET, SO_LINGER,
                        reinterpret_cast<const char*>(&linger_option),
                        sizeof(linger_option)) == 0;
#else
    int enable = 1;
    return ::setsockopt(ToNative(fd), SOL_SOCKET, SO_REUSEADDR, &enable,
                        sizeof(enable)) == 0;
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
#if defined(__linux__)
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
#else   // !defined(__linux__)
/// @brief Windows 没有 SIGPIPE 信号（向已关闭连接写入返回
///        WSAECONNRESET/WSAECONNABORTED，不会杀死进程），空实现。
class ScopedSigpipeBlock {
public:
    ScopedSigpipeBlock() = default;
};
#endif  // defined(__linux__)

/// @brief `accept()` 新连接是否自动开启 TCP_NODELAY 的进程级开关。
/// @details 读多写少；用原子变量，测试里做「关闭 / 开启」A/B 对比时无数据竞争。
std::atomic<bool> g_tcp_nodelay_default{true};


#if defined(_WIN32)
// ===========================================================================
// sendmsg / recvmsg 的 Winsock 等价实现
// ===========================================================================
// POSIX 的 `sendmsg`/`recvmsg` 在 Winsock 里**不是缺能力**，而是分成两层：
//
// 1. **WSASendMsg / WSARecvMsg**——真正的等价物：支持 `msg_name` 目标/来源
//    地址、辅助数据（`Control`/`msg_control`）、`MSG_*` 出参。它们**不是导出
//    符号**，必须用 `WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 在运行时向
//    provider 取函数指针（`WSAID_WSASENDMSG` / `WSAID_WSARECVMSG`）；
// 2. **WSASend / WSARecv / WSASendTo / WSARecvFrom**——静态导出的降级路径。
//    它们同样接受 `WSABUF` **数组**（= iovec 数组），一次调用提交全部缓冲；
//    区别是 `WSASend*` 不接受目标地址（要求已 connect）、`WSARecvFrom` 才回写
//    来源地址。
//
// ## 消息边界（与 Linux 对齐的核心）
// - **UDP/原始套接字**：`WSASendMsg` 把整个 `WSABUF` 数组作为**一个**数据报
//   提交，`WSARecvMsg` 一次只返回**一个**完整数据报——与 Linux `sendmsg`/
//   `recvmsg` 完全一致。`send_batch`/`recv_batch` 只是循环调用这两个原语，
//   每个数据报仍各自独立成包，绝不会把两包粘在一起；
// - **流式套接字**：没有消息边界概念，`WSASend`/`WSARecv` 的 `WSABUF` 数组
//   与 `writev`/`readv` 等价；
// - **截断**：`WSARecvMsg` 在缓冲区不足时返回 `WSAEMSGSIZE`，数据报已被消费，
//   `dwNumberOfBytesRecvd` 是复制进缓冲的字节数，`dwFlags` 带 `MSG_TRUNC`。
//   Linux `recvmsg`（未传 `MSG_TRUNC`）同样是「返回已复制字节数 + `msg_flags`
//   置 `MSG_TRUNC`」，因此这里把 `WSAEMSGSIZE` 归一成**成功 + 截断标记**，
//   不把部分数据报当错误抛给上层。
//
// ## 扩展指针取不到怎么办
// 不返回 `ENOSYS`：改走降级路径（`WSASend`/`WSARecv` 或 `WSASendTo`/
// `WSARecvFrom`），**仍然一次调用提交全部 iovec（UDP 仍是一个数据报）**。
// 唯一需要用户态拷贝的情形是「有目标地址 + 多段 iovec」，因为 Winsock 的
// `WSASendTo` 只接受单个 `WSABUF`；此时按 iovec 顺序拼成一个数据报再发，
// 字节与边界不变，代价是一次拷贝（仅老系统/非标准 provider 会出现）。
//
// ## iovec ↔ WSABUF 的真实陷阱
// 两个结构**字段顺序相反、字段类型不同**：
//   POSIX `struct iovec { void* iov_base; size_t iov_len; }`
//   Winsock `WSABUF      { u_long len;     char*  buf;     }`
// 64 位下 iovec 是 `{8 字节指针, 8 字节长度}`，WSABUF 是 `{4 字节长度 + 4 字节填充,
// 8 字节指针}`——`reinterpret_cast<WSABUF*>(iovec_array)` 会把指针当长度、把长度
// 当指针，**必然崩溃且看不出规律**。所以这里只能逐项搬运（见 WsaBufferArray）。
// 下面的 static_assert 把「布局不同」这件事钉死在编译期：若将来某个 SDK 把
// WSABUF 改成与 iovec 同布局，断言会失败，提醒重新评估这段转换。
static_assert(!std::is_same<decltype(iovec::iov_base), decltype(WSABUF::len)>::value,
              "iovec 的首字段是 void*、WSABUF 的首字段是 32 位 ULONG："
              "两者大小相同但布局相反，禁止 reinterpret_cast，必须逐项转换");
static_assert(sizeof(iovec) == sizeof(WSABUF),
              "iovec 与 WSABUF 在 64 位下同为 16 字节（这正是「看起来能互换」的"
              "陷阱）；大小不同说明平台布局假设已失效，必须重新检查转换代码");

/// @brief `WSASendMsg` 的函数指针签名。
/// @note 不用 `<mswsock.h>` 的 `LPFN_WSASENDMSG`：它在 Windows SDK 里被
///       `_WIN32_WINNT >= 0x0600` 守卫；更麻烦的是 MinGW-w64 13 的
///       `LPFN_WSARECVMSG` **少一个 `lpFlags` 参数**（头文件 bug），照抄会
///       在运行期把 flags 指针当 overlapped 传，直接崩。这里用官方真实签名。
using WsaSendMsgFn = int(WSAAPI*)(SOCKET, LPWSAMSG, DWORD, LPDWORD,
                                  LPWSAOVERLAPPED,
                                  LPWSAOVERLAPPED_COMPLETION_ROUTINE);
/// @brief `WSARecvMsg` 的函数指针签名（6 参数，含输入/输出 `lpFlags`）。
using WsaRecvMsgFn = int(WSAAPI*)(SOCKET, LPWSAMSG, LPDWORD, LPDWORD,
                                  LPWSAOVERLAPPED,
                                  LPWSAOVERLAPPED_COMPLETION_ROUTINE);

/// @brief `WSAID_WSASENDMSG` 的 GUID 值（接口标识，与系统/SDK 版本无关）。
/// @note 自己定义而不是用 `<mswsock.h>` 的宏：那个宏在
///       `_WIN32_WINNT < 0x0600` 时不存在，而扩展指针在 Windows 2000+ 的
///       msafd provider 上一直可用——不能因为目标 SDK 版本低就放弃。
const GUID kWsaIdSendMsg{0xa441e712, 0x754f, 0x43ca,
                         {0x84, 0xa7, 0x0d, 0xee, 0x44, 0xcf, 0x60, 0x6d}};
/// @brief `WSAID_WSARECVMSG` 的 GUID 值。
const GUID kWsaIdRecvMsg{0xf689d7c8, 0x6f1f, 0x436b,
                         {0x8a, 0x53, 0xe5, 0x4f, 0xe3, 0x51, 0xc3, 0x22}};

/// @brief 进程级缓存的 `WSASendMsg` 指针；nullptr 表示不可用（走降级路径）。
std::atomic<WsaSendMsgFn> g_wsa_send_msg{nullptr};
/// @brief 进程级缓存的 `WSARecvMsg` 指针；nullptr 表示不可用（走降级路径）。
std::atomic<WsaRecvMsgFn> g_wsa_recv_msg{nullptr};
/// @brief `WSARecvMsg` 是否仍可用于接收（运行期降级开关，见 RecvMsgOnce）。
/// @details 扩展指针能取到不代表能调用：MinGW 13 + Windows 上，UDP socket
///          调用 `WSARecvMsg` 返回 `ERROR_INVALID_HANDLE(6)`，经 `WsaToErrno`
///          变成 `EIO`，而同一 socket 的 `WSARecvFrom` 正常。因此首次遇到
///          「非 WSAEWOULDBLOCK 的扩展调用失败」就永久关闭扩展路径，后续
///          直接走静态导出的 `WSARecv`/`WSARecvFrom`——后者同样保证
///          「一包一个数据报」并回写来源地址，覆盖 `recv_from` 的全部契约。
std::atomic<bool> g_wsa_recv_msg_usable{true};
/// @brief 是否已经完成一次解析（成功或失败都置真，失败不重试）。
std::atomic<bool> g_wsa_msg_resolved{false};
/// @brief 保护首次解析（进程级只做一次 WSAIoctl 探测）。
std::mutex g_wsa_msg_resolve_mutex;

/// @brief Winsock 错误码 → errno 值。
/// @note 实现在 platform/last_error（tunnel/rpc/p2p/relay 都要用，已下沉）；
///       这里只做转发，避免同一张映射表在多个模块各写一份。
using platform::WsaToErrno;

/// @brief 向 provider 查询一个扩展函数指针。
/// @param socket [in] 任意已创建的 socket（provider 能力与具体套接字无关）。
/// @param id [in] 扩展函数 GUID（`kWsaIdSendMsg` / `kWsaIdRecvMsg`）。
/// @param out [out] 接收函数指针；长度必须为 `sizeof(指针)`。
/// @param out_size [in] `out` 的字节数。
/// @return true=查询成功；false=该 provider 不支持（调用方走降级路径）。
bool QueryExtensionPointer(SOCKET socket, const GUID& id, void* out,
                           DWORD out_size) noexcept {
    DWORD returned = 0;
    return ::WSAIoctl(socket, SIO_GET_EXTENSION_FUNCTION_POINTER,
                      const_cast<GUID*>(&id), sizeof(id), out, out_size,
                      &returned, nullptr, nullptr) == 0;
}

/// @brief 解析并缓存 `WSASendMsg`/`WSARecvMsg` 函数指针（进程级一次）。
/// @param probe [in] 调用方当前 socket（可为 invalid）；仅用于首次探测。
/// @note 先用调用方 socket 试，失败再用临时 `AF_INET/SOCK_DGRAM` socket 试——
///       扩展能力属于 provider，标准 msafd 一定能给出指针；两者都失败才
///       标记不可用（此后所有调用走 `WSASend`/`WSARecv` 降级，**不返回 ENOSYS**）。
void ResolveWsaMsgFunctions(SOCKET probe) noexcept {
    // step1: 已解析（无论成败）直接返回——热路径只读一个 acquire 原子。
    if (g_wsa_msg_resolved.load(std::memory_order_acquire)) return;
    // step2: 串行化首次探测，避免多个 Socket 并发各做一次 WSAIoctl。
    std::lock_guard<std::mutex> lock(g_wsa_msg_resolve_mutex);
    if (g_wsa_msg_resolved.load(std::memory_order_relaxed)) return;
    // Winsock 未初始化时 socket()/WSAIoctl 必然失败：不发布 resolved，
    // 下次调用再重试（避免把「未初始化」误判成「扩展能力不可用」）。
    if (!EnsureWinsock()) return;
    // step3: 先用调用方 socket 探测（第三方 LSP 可能只在特定 provider 上可用）。
    WsaSendMsgFn send_msg = nullptr;
    WsaRecvMsgFn recv_msg = nullptr;
    bool send_ok = false;
    bool recv_ok = false;
    if (probe != INVALID_SOCKET) {
        send_ok = QueryExtensionPointer(probe, kWsaIdSendMsg, &send_msg,
                                        sizeof(send_msg));
        recv_ok = QueryExtensionPointer(probe, kWsaIdRecvMsg, &recv_msg,
                                        sizeof(recv_msg));
    }
    // step4: 失败则用临时标准 socket 探测；扩展指针是进程级能力，可跨 socket 使用。
    if (!send_ok || !recv_ok) {
        const SOCKET temporary = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (temporary != INVALID_SOCKET) {
            if (!send_ok) {
                send_ok = QueryExtensionPointer(temporary, kWsaIdSendMsg, &send_msg,
                                                sizeof(send_msg));
            }
            if (!recv_ok) {
                recv_ok = QueryExtensionPointer(temporary, kWsaIdRecvMsg, &recv_msg,
                                                sizeof(recv_msg));
            }
            (void)::closesocket(temporary);
        }
    }
    // step5: 发布结果（失败也发布 resolved，避免每次收发都重试探测）。
    g_wsa_send_msg.store(send_ok ? send_msg : nullptr, std::memory_order_release);
    g_wsa_recv_msg.store(recv_ok ? recv_msg : nullptr, std::memory_order_release);
    g_wsa_msg_resolved.store(true, std::memory_order_release);
}

/// @brief iovec → WSABUF 的临时数组（≤16 段用栈内存储，避免每包一次堆分配）。
/// @note 段数 >16 时会分配堆内存，因此 SendMsgOnce/RecvMsgOnce **不是**
///       noexcept——异常必须能向上传播，而不是在 OOM 时 std::terminate。
/// @note 转换必须逐项做：`iov_base` 是 `void*`、`iov_len` 是 `size_t`，而
///       `WSABUF.buf` 是 `char*`、`WSABUF.len` 是 `ULONG`，且字段顺序相反。
class WsaBufferArray {
public:
    /// @param count [in] 段数；后续 Convert 传入的数组长度必须与之一致。
    explicit WsaBufferArray(std::size_t count) : m_count(count) {
        if (count > kInlineCapacity) {
            m_heap.resize(count);
            m_data = m_heap.data();
        }
    }
    WsaBufferArray(const WsaBufferArray&) = delete;
    WsaBufferArray& operator=(const WsaBufferArray&) = delete;

    /// @brief 逐项搬运 iovec → WSABUF；`source` 在 `m_count == 0` 时可为空。
    void Convert(const iovec* source) noexcept {
        for (std::size_t index = 0; index < m_count; ++index) {
            m_data[index].buf = static_cast<char*>(source[index].iov_base);
            m_data[index].len = static_cast<ULONG>(source[index].iov_len);
        }
    }
    /// @return 可直接交给 `WSASend*`/`WSARecv*` 的 `WSABUF` 数组。
    WSABUF* data() noexcept { return m_data; }
    /// @return 段数（未取窄，调用方负责转 `DWORD`）。
    std::size_t size() const noexcept { return m_count; }

private:
    static constexpr std::size_t kInlineCapacity = 16;
    std::size_t m_count;
    WSABUF m_inline[kInlineCapacity]{};
    std::vector<WSABUF> m_heap;
    WSABUF* m_data = m_inline;
};

/// @brief 校验 iovec 数组能否无损映射到 `WSABUF`。
/// @param buffers [in] iovec 数组；`count > 0` 时不可为 nullptr。
/// @param count [in] 段数。
/// @return 0=可以映射；否则为 `WSAEFAULT`/`WSAEINVAL`。
/// @note `WSABUF.len` 是 32 位 `ULONG`：单段超过 4 GiB-1 会静默截断，必须拒绝，
///       与 Linux `sendmsg` 对超长段的 `EINVAL`/`EMSGSIZE` 行为同向。
int ValidateIovecs(const iovec* buffers, std::size_t count) noexcept {
    if (count == 0) return 0;
    if (buffers == nullptr) return WSAEFAULT;
    if (count > 0xFFFFFFFFu) return WSAEINVAL;
    for (std::size_t index = 0; index < count; ++index) {
        if (buffers[index].iov_len > 0xFFFFFFFFu) return WSAEINVAL;
    }
    return 0;
}

/// @brief 发送方向允许透传给 Winsock 的 `MSG_*` 输入标志白名单。
/// @details 两平台的同名宏数值并不相同（`MSG_WAITALL`：Winsock 0x8、
///          Linux 0x100；`MSG_TRUNC`：0x100 / 0x20），调用方本来就用本平台的
///          宏拼 flags，因此这里**不做数值翻译**（否则会把 Linux 语义错译）。
///          需要消灭的是另一类问题：Linux 专有输入位（`MSG_DONTWAIT`、
///          `MSG_NOSIGNAL`、`MSG_MORE`、`MSG_CMSG_CLOEXEC`…）在 Winsock 上
///          没有定义，原样传给 `WSASendMsg` 会被以 `WSAEINVAL` 拒绝整次调用。
///          白名单只保留语义确定且被 Winsock 接受的三个位。
DWORD ToWsaSendFlags(int flags) noexcept {
    DWORD wsa = 0;
    if ((flags & MSG_OOB) != 0) wsa |= MSG_OOB;
    if ((flags & MSG_DONTROUTE) != 0) wsa |= MSG_DONTROUTE;
    return wsa;
}

/// @brief 接收方向允许透传给 Winsock 的 `MSG_*` 输入标志白名单。
/// @details `MSG_WAITALL` 只在 Windows 有（0x8），Linux 的 0x100 不会被
///          上层带到 Windows；`MSG_TRUNC` 是**输出**标志，不作为输入透传。
DWORD ToWsaRecvFlags(int flags) noexcept {
    DWORD wsa = 0;
    if ((flags & MSG_OOB) != 0) wsa |= MSG_OOB;
    if ((flags & MSG_PEEK) != 0) wsa |= MSG_PEEK;
    if ((flags & MSG_WAITALL) != 0) wsa |= MSG_WAITALL;
    return wsa;
}

/// @brief 一次非阻塞发送尝试（不等待、不重试 EINTR）。
/// @param socket [in] 原生 Winsock 句柄。
/// @param message [in] POSIX `msghdr`（只读）；`msg_iov` 的缓冲区必须可读。
/// @param flags [in] 透传的 send flags（Linux 专有位在 Windows 上无意义）。
/// @param prefer_extension [in] true=优先 `WSASendMsg`（数据报/原始套接字，
///        需要目标地址与逐包边界）；false=直接用 `WSASend`/`WSASendTo`
///        （流式套接字语义等价，且不必为每条连接探测）。
/// @param sent_bytes [out] 成功时写入本轮提交的字节数；失败时保持原值。
/// @return 0=成功；否则为 Winsock 错误码（`WSAEWOULDBLOCK` 表示需要等待）。
int SendMsgOnce(SOCKET socket, const msghdr& message, int flags,
                bool prefer_extension, DWORD* sent_bytes) {
    // step1: 先把能映射、能表达的检查做完，避免把截断值交给内核。
    const int invalid = ValidateIovecs(message.msg_iov, message.msg_iovlen);
    if (invalid != 0) return invalid;
    if (message.msg_controllen > 0xFFFFFFFFu) return WSAEINVAL;
    WsaBufferArray buffers(message.msg_iovlen);
    buffers.Convert(message.msg_iov);
    const DWORD wsa_flags = ToWsaSendFlags(flags);

    // step2: 扩展函数可用时优先走它——一次调用提交全部 iovec，`msg_name`
    //        直接作为目标地址（这等价于 Linux sendmsg 的完整语义）。
    if (prefer_extension) {
        if (const WsaSendMsgFn send_msg =
                g_wsa_send_msg.load(std::memory_order_acquire)) {
            WSAMSG translated{};
            translated.name = static_cast<LPSOCKADDR>(message.msg_name);
            translated.namelen = static_cast<INT>(message.msg_namelen);
            translated.lpBuffers = buffers.data();
            translated.dwBufferCount = static_cast<DWORD>(buffers.size());
            translated.Control.buf = static_cast<char*>(message.msg_control);
            translated.Control.len = static_cast<ULONG>(message.msg_controllen);
            translated.dwFlags = wsa_flags;
            if (send_msg(socket, &translated, wsa_flags, sent_bytes, nullptr,
                         nullptr) == 0) {
                return 0;
            }
            const int error = ::WSAGetLastError();
            // 该 provider 不认扩展函数：退回静态导出 API（消息边界仍由
            // 「一次调用提交全部 WSABUF」保证），其它错误如实上抛。
            if (error != WSAEOPNOTSUPP) return error;
        }
    }

    // step3: 降级路径（扩展指针不可用，或调用方明确要求流式语义）。
    // 3a. 有目标地址：Winsock 的 WSASendTo 只接受单个 WSABUF。
    if (message.msg_name != nullptr && message.msg_namelen != 0) {
        const auto* destination = static_cast<const sockaddr*>(message.msg_name);
        const int destination_length = static_cast<int>(message.msg_namelen);
        if (buffers.size() <= 1) {
            WSABUF single{};
            if (buffers.size() == 1) single = buffers.data()[0];
            if (::WSASendTo(socket, &single, static_cast<DWORD>(buffers.size()),
                            sent_bytes, wsa_flags, destination, destination_length,
                            nullptr, nullptr) == 0) {
                return 0;
            }
            return ::WSAGetLastError();
        }
        // 多段 + 目标地址：UDP 的 sendmsg 语义本来就是「把全部 iovec 顺序拼成
        // 一个数据报」，拼好后再 WSASendTo 与逐段发送有本质区别：后者会产生
        // 多个数据报，破坏消息边界。这里的拷贝是降级路径的唯一代价。
        std::size_t total = 0;
        for (std::size_t index = 0; index < buffers.size(); ++index) {
            total += buffers.data()[index].len;
        }
        std::vector<char> merged(total);
        std::size_t offset = 0;
        for (std::size_t index = 0; index < buffers.size(); ++index) {
            const ULONG length = buffers.data()[index].len;
            if (length != 0) {
                std::memcpy(merged.data() + offset, buffers.data()[index].buf,
                            length);
            }
            offset += length;
        }
        WSABUF single{};
        single.buf = merged.data();
        single.len = static_cast<ULONG>(total);
        if (::WSASendTo(socket, &single, 1, sent_bytes, wsa_flags, destination,
                        destination_length, nullptr, nullptr) == 0) {
            return 0;
        }
        return ::WSAGetLastError();
    }
    // 3b. 无目标地址（已 connect）：WSASend 一次提交整个 WSABUF 数组，
    //     与 writev 同语义；UDP 上仍然是一个数据报。
    if (::WSASend(socket, buffers.data(), static_cast<DWORD>(buffers.size()),
                  sent_bytes, wsa_flags, nullptr, nullptr) == 0) {
        return 0;
    }
    return ::WSAGetLastError();
}

/// @brief 一次非阻塞接收尝试（不等待、不重试 EINTR）。
/// @param socket [in] 原生 Winsock 句柄。
/// @param message [in,out] POSIX `msghdr`：调用方准备 `msg_name`/`msg_iov`，
///        成功后本函数回写 `msg_namelen`/`msg_controllen`/`msg_flags`。
/// @param flags [in] 透传的 recv flags（`MSG_PEEK` 等）。
/// @param prefer_extension [in] true=优先 `WSARecvMsg`（能同时回写来源地址与
///        辅助数据）；false=用 `WSARecv`/`WSARecvFrom`。
/// @param received_bytes [out] 成功（含被截断）时写入复制到的字节数。
/// @return 0=成功；否则为 Winsock 错误码（`WSAEWOULDBLOCK` 表示需要等待）。
/// @note 缓冲区不足（`WSAEMSGSIZE`）按**成功 + `MSG_TRUNC`** 返回：数据报已被
///       消费、只剩已复制部分，与 Linux `recvmsg` 不带 `MSG_TRUNC` 入参时的
///       行为一致；报错会让上层把「一个被截断的完整包」误判成「没收到」。
int RecvMsgOnce(SOCKET socket, msghdr& message, int flags, bool prefer_extension,
                DWORD* received_bytes) {
    // step1: 校验可映射性（与发送同一条约束）。
    const int invalid = ValidateIovecs(message.msg_iov, message.msg_iovlen);
    if (invalid != 0) return invalid;
    if (message.msg_controllen > 0xFFFFFFFFu) return WSAEINVAL;
    WsaBufferArray buffers(message.msg_iovlen);
    buffers.Convert(message.msg_iov);
    DWORD wsa_flags = ToWsaRecvFlags(flags);

    // step2: 扩展函数可用时优先走它。
    if (prefer_extension &&
        g_wsa_recv_msg_usable.load(std::memory_order_acquire)) {
        if (const WsaRecvMsgFn recv_msg =
                g_wsa_recv_msg.load(std::memory_order_acquire)) {
            WSAMSG translated{};
            translated.name = static_cast<LPSOCKADDR>(message.msg_name);
            translated.namelen = static_cast<INT>(message.msg_namelen);
            translated.lpBuffers = buffers.data();
            translated.dwBufferCount = static_cast<DWORD>(buffers.size());
            translated.Control.buf = static_cast<char*>(message.msg_control);
            translated.Control.len = static_cast<ULONG>(message.msg_controllen);
            translated.dwFlags = wsa_flags;
            // 扩展调用的 in/out flags 必须与降级路径隔离：失败时 provider
            // 可能已回写非零值，复用同一个变量会让 WSARecvFrom 因非法
            // flags 返回 WSAEOPNOTSUPP，把「可降级」变成整次接收失败。
            DWORD extension_flags = wsa_flags;
            if (recv_msg(socket, &translated, received_bytes, &extension_flags,
                         nullptr, nullptr) == 0) {
                // 回写双向字段：POSIX msghdr 与 WSAMSG 都是 in/out 结构。
                message.msg_namelen = static_cast<socklen_t>(translated.namelen);
                message.msg_controllen =
                    static_cast<std::size_t>(translated.Control.len);
                message.msg_flags = static_cast<int>(translated.dwFlags);
                return 0;
            }
            const int error = ::WSAGetLastError();
            if (error == WSAEMSGSIZE) {
                message.msg_namelen = static_cast<socklen_t>(translated.namelen);
                message.msg_controllen =
                    static_cast<std::size_t>(translated.Control.len);
                message.msg_flags =
                    static_cast<int>(translated.dwFlags | MSG_TRUNC);
                return 0;
            }
            // 非「暂无数据」的失败说明扩展函数不可调用（provider 声明支持
            // 但实际返回 WSAEOPNOTSUPP/ERROR_INVALID_HANDLE 等）。此时不能
            // 把错误直接抛给上层：WSARecv/WSARecvFrom 是静态导出的等价
            // 路径，同样保证数据报边界并回写来源地址，能把本次接收完成。
            // 关闭扩展路径可避免每个数据报重复一次失败调用。
            if (error == WSAEWOULDBLOCK) return error;
            g_wsa_recv_msg_usable.store(false, std::memory_order_release);
        }
    }

    // step3: 降级路径。
    // 3a. 调用方需要来源地址：WSARecvFrom 只接受单个 WSABUF。
    if (message.msg_name != nullptr && message.msg_namelen != 0) {
        auto* from = static_cast<sockaddr*>(message.msg_name);
        int from_length = static_cast<int>(message.msg_namelen);
        if (buffers.size() <= 1) {
            WSABUF single{};
            if (buffers.size() == 1) single = buffers.data()[0];
            if (::WSARecvFrom(socket, &single, static_cast<DWORD>(buffers.size()),
                              received_bytes, &wsa_flags, from, &from_length, nullptr,
                              nullptr) == 0) {
                message.msg_namelen = static_cast<socklen_t>(from_length);
                message.msg_flags = static_cast<int>(wsa_flags);
                return 0;
            }
            const int error = ::WSAGetLastError();
            if (error == WSAEMSGSIZE) {
                message.msg_namelen = static_cast<socklen_t>(from_length);
                message.msg_flags = static_cast<int>(wsa_flags | MSG_TRUNC);
                return 0;
            }
            return error;
        }
        // 多段 + 需要来源地址：先收到一块连续临时缓冲，再按 iovec 顺序分散。
        // 数据报边界由「一次 WSARecvFrom 只收一个数据报」保证；这里的拷贝
        // 只在扩展函数不可用时发生。
        std::size_t total = 0;
        for (std::size_t index = 0; index < buffers.size(); ++index) {
            total += buffers.data()[index].len;
        }
        std::vector<char> contiguous(total);
        WSABUF single{};
        single.buf = contiguous.data();
        single.len = static_cast<ULONG>(total);
        const int result = ::WSARecvFrom(socket, &single, 1, received_bytes,
                                        &wsa_flags, from, &from_length, nullptr,
                                        nullptr);
        const int error = result == 0 ? 0 : ::WSAGetLastError();
        if (result == 0 || error == WSAEMSGSIZE) {
            std::size_t remaining = static_cast<std::size_t>(*received_bytes);
            std::size_t offset = 0;
            for (std::size_t index = 0; index < buffers.size() && remaining > 0;
                 ++index) {
                const std::size_t chunk =
                    std::min<std::size_t>(remaining, buffers.data()[index].len);
                if (chunk != 0) {
                    std::memcpy(buffers.data()[index].buf, contiguous.data() + offset,
                                chunk);
                }
                offset += chunk;
                remaining -= chunk;
            }
            message.msg_namelen = static_cast<socklen_t>(from_length);
            message.msg_flags =
                static_cast<int>(error == WSAEMSGSIZE ? (wsa_flags | MSG_TRUNC)
                                                      : wsa_flags);
            return 0;
        }
        return error;
    }
    // 3b. 不需要来源地址：WSARecv 一次提交整个 WSABUF 数组。
    if (::WSARecv(socket, buffers.data(), static_cast<DWORD>(buffers.size()),
                  received_bytes, &wsa_flags, nullptr, nullptr) == 0) {
        message.msg_flags = static_cast<int>(wsa_flags);
        return 0;
    }
    const int error = ::WSAGetLastError();
    if (error == WSAEMSGSIZE) {
        message.msg_flags = static_cast<int>(wsa_flags | MSG_TRUNC);
        return 0;
    }
    return error;
}
#endif  // defined(_WIN32)

/// @brief 读最近一次 socket 系统调用的错误码，并统一到 `errno` 语义。
///
/// ## 定位
/// Linux 的 `accept`/`connect`/`bind`/`listen`/`getsockopt` 失败都写 `errno`；
/// Winsock 的同名调用**只写** `WSAGetLastError()`，`errno` 保持旧值。直接比较
/// `errno == EAGAIN` 会让非阻塞 `accept` 永远进不了「暂无连接」分支、非阻塞
/// `connect` 被判成立即失败。本函数是 socket.cpp 里唯一允许读 socket 错误码的
/// 入口，必须在失败调用之后**立即**调用（中间任何函数调用都可能覆盖它）。
///
/// @return errno 语义的错误码（Windows 经 `WsaToErrno` 映射；非阻塞 connect 的
///         `WSAEWOULDBLOCK` 映射为 `EAGAIN`）。
int LastSocketErrno() noexcept {
#if defined(_WIN32)
    // 复用 platform 层：它保证 Windows 读 WSAGetLastError()、Linux 读 errno。
    return WsaToErrno(platform::LastSocketErrorCode());
#else
    return errno;
#endif
}

int poll_wait(SocketHandle fd, short events, std::chrono::milliseconds timeout) {
#if defined(_WIN32)
    // WSAPoll 与 socket 一样要求进程已 WSAStartup；失败时 errno 已设置。
    if (!EnsureWinsock()) return errno;
#endif
    const int milliseconds = timeout == std::chrono::milliseconds::max()
        ? -1 : static_cast<int>(std::min<std::int64_t>(timeout.count(), INT_MAX));
    // 轮询原语统一走 net_types.hpp 的 PollSocketOnce：Windows 内部是 WSAPoll，
    // POSIX 内部是 poll(2)（Hook 接管，保持 park 语义）。本文件不再直接出现
    // WSAPoll/poll 调用，错误码映射与 revents 判定保持原样。
    for (;;) {
        short revents = 0;
        const int result = ::PollSocketOnce(fd, events, milliseconds, &revents);
        if (result >= 0) {
            if (result == 0) return ETIMEDOUT;
            if ((revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                return (revents & POLLNVAL) != 0 ? EBADF : 0;
            }
            return 0;
        }
#if defined(_WIN32)
        const int error = ::WSAGetLastError();
        if (error != WSAEINTR) return WsaToErrno(error);
#else
        if (errno != EINTR) return errno;
#endif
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
void NotifySocketObserver(SocketHandle fd, int event) noexcept {
    if (!IsValidSocket(fd)) return;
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

Socket::Socket(int family, int type, int protocol, SocketHandle fd, bool owner)
    : m_fd(fd), m_family(family), m_type(type), m_protocol(protocol), m_owner(owner) {
    if (IsValidSocket(m_fd)) {
        const int saved_errno = errno;
        if (!init_nonblock()) {
            const int error = errno == 0 ? EIO : errno;
            // owner=false 时 fd 仍归调用方，不能替调用方关闭；owner=true
            // 时构造失败必须释放 fd，避免留下不可等待的阻塞句柄。
            if (m_owner) {
                (void)CloseNative(m_fd);
            }
            m_fd = kInvalidSocket;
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
Socket::Ptr Socket::FromFd(SocketHandle fd, int family, int type, int protocol,
                           bool owner) {
    if (!IsValidSocket(fd)) return {};
    auto socket = Ptr(new Socket(family, type, protocol, fd, owner));
    if (!socket->valid()) return {};
    return socket;
}
Socket::Ptr Socket::CreateTCP(int family) {
    // Windows 的 socket() 要求先 WSAStartup；失败时 errno 已设置。
    if (!EnsureWinsock()) return {};
    // `socket(2)` 在 Linux 返回 int，Windows 返回 64 位 `SOCKET`；
    // 直接以 SocketHandle 承接原生句柄，避免高 32 位被截断。
#if defined(_WIN32)
    const SocketHandle fd = static_cast<SocketHandle>(::socket(family, SOCK_STREAM, 0));
#else
    const SocketHandle fd =
        static_cast<SocketHandle>(::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0));
#endif
    return !IsValidSocket(fd) ? Ptr{} : FromFd(fd, family, SOCK_STREAM, 0);
}
Socket::Ptr Socket::CreateUDP(int family) {
    if (!EnsureWinsock()) return {};
#if defined(_WIN32)
    const SocketHandle fd = static_cast<SocketHandle>(::socket(family, SOCK_DGRAM, 0));
#else
    const SocketHandle fd =
        static_cast<SocketHandle>(::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0));
#endif
    return !IsValidSocket(fd) ? Ptr{} : FromFd(fd, family, SOCK_DGRAM, 0);
}
Socket::Ptr Socket::CreateUnix(bool datagram) {
    if (!EnsureWinsock()) return {};
    const int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
#if defined(_WIN32)
    const SocketHandle fd = static_cast<SocketHandle>(::socket(AF_UNIX, type, 0));
#else
    const SocketHandle fd = static_cast<SocketHandle>(::socket(AF_UNIX, type | SOCK_CLOEXEC, 0));
#endif
    return !IsValidSocket(fd) ? Ptr{} : FromFd(fd, AF_UNIX, type, 0);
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
bool Socket::begin_operation(SocketHandle& fd) noexcept {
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
    const SocketHandle snapshot = m_fd_fast.load(std::memory_order_acquire);
    if (!IsValidSocket(snapshot)) {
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
        return wait_fd_closed ? (!IsValidSocket(m_fd))
                              : (m_inflight.load(std::memory_order_acquire) == 0);
    });
}
void Socket::finalize_deferred_close() noexcept {
    SocketHandle fd = kInvalidSocket;
    bool owner = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_close_pending || m_inflight.load(std::memory_order_acquire) != 0 || !IsValidSocket(m_fd)) {
            return;
        }
        // 在状态锁内一次性摘除 fd，保证只有一个最终关闭者。
        fd = m_fd;
        owner = m_owner;
        m_fd = kInvalidSocket;
        m_fd_fast.store(kInvalidSocket, std::memory_order_release);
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
    // 关闭标记一旦为真就永久为真，且所有把 m_fd 置 kInvalidSocket 的路径都先置位它，
    // 因此单次 acquire 读即可回答「还能不能用」，不必再抢 m_mutex。
    return m_closing_flag.load(std::memory_order_acquire);
}
SocketHandle Socket::fd() const noexcept {
    // 无锁快照（与 begin_operation 取到的是同一个发布点）；语义仍是「瞬时值」，
    // 调用方不应跨系统调用持有它。
    return m_fd_fast.load(std::memory_order_acquire);
}
bool Socket::valid() const noexcept { return IsValidSocket(fd()); }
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
#if defined(_WIN32)
    // Windows 没有 fcntl：非阻塞由 WSA 的 ioctlsocket(FIONBIO) 控制。
    u_long nonblocking = 1;
    if (::ioctlsocket(ToNative(m_fd), FIONBIO, &nonblocking) != 0) {
        return false;
    }
#else
#ifdef SYS_fcntl
    const long flags = ::syscall(SYS_fcntl, ToNative(m_fd), F_GETFL, 0);
#else
    const long flags = ::fcntl(ToNative(m_fd), F_GETFL, 0);
#endif
    if (flags < 0) {
        return false;
    }
    if ((flags & O_NONBLOCK) == 0 &&
        ::fcntl(ToNative(m_fd), F_SETFL,
                static_cast<int>(flags) | O_NONBLOCK) != 0) {
        return false;
    }
#endif  // defined(_WIN32)
    FdManager::instance().set_nonblock(m_fd, false, true);
    // 这里不调用 hook::mark_system_nonblocking：Socket 可以包装任意来源的 fd
    // （socketpair、用户自己的 socket），强制把它纳入 Hook 的 park 路径会
    // 绕过 set_waiter() 注册的自定义等待器。只有 accept() 出来的连接明确
    // 属于运行时自己，那个调用点在 Socket::accept 里。
    return true;
}
int Socket::last_error() const noexcept {
    int error = 0; socklen_t length = sizeof(error);
    const bool got_option = get_option(SOL_SOCKET, SO_ERROR, &error, &length);
    // get_option 在系统调用失败后立刻把错误码落到 errno（Windows 已完成
    // Winsock → errno 映射，见 get_option）；这里读 errno 才是正确错误域。
    if (!got_option) return errno;
#if defined(_WIN32)
    // Windows 的 SO_ERROR 写回的是 Winsock 错误码（如 WSAECONNREFUSED=10061），
    // 不是 errno；调用方用 strerror/错误分类器，必须映射回 errno 域。
    return WsaToErrno(error);
#else
    return error;
#endif
}
SocketHandle Socket::release() noexcept {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (!IsValidSocket(m_fd)) { m_owner = false; return kInvalidSocket; }
    if (m_closing) {
        lock.unlock();
        (void)wait_close_state(true);
        lock.lock();
        m_owner = false;
        return kInvalidSocket;
    }
    const SocketHandle fd = m_fd;
    m_closing = true;
    m_closing_flag.store(true, std::memory_order_release);
    ++m_generation;
    lock.unlock();
    io::IOManager::NotifyCloseAll(fd);
    if (!wait_close_state(false)) {
        // 无法同步等待时不能把 fd 返回给调用方。返回 kInvalidSocket，并由最后一个
        // 在途操作或此处负责最终关闭，避免 fd 所有权无人承接。
        {
            std::lock_guard<std::mutex> pending_lock(m_mutex);
            m_close_pending = true;
        }
        finalize_deferred_close();
        return kInvalidSocket;
    }
    lock.lock();
    m_fd = kInvalidSocket; m_owner = false; m_connected = false;
    m_fd_fast.store(kInvalidSocket, std::memory_order_release);
    lock.unlock();
    if (IsValidSocket(fd)) FdManager::instance().erase(fd);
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
    if (!EnsureWinsock()) return false;
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
    const bool result = ::bind(ToNative(fd), address.addr(), address.addr_len()) == 0;
    if (!result) {
        // 先固化错误码：Windows 的 bind 只写 WSAGetLastError()，errno 是旧值。
        // 读出来后回写 errno，保证「失败时 errno 已设置」的对外契约两端一致；
        // to_string()/日志会分配内存，必须在此之前完成。
        const int saved_errno = LastSocketErrno();
        errno = saved_errno;
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("net.socket"))
            << "bind failed: " << address.to_string()
            << " errno=" << saved_errno;
    }
    end_operation(); return result;
}
bool Socket::listen(int backlog) {
    if (!EnsureWinsock()) return false;
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
    const bool result = ::listen(ToNative(fd), backlog) == 0;
    if (!result) {
        // 同 bind：Winsock 只写 WSAGetLastError()，errno 是旧值。
        const int saved_errno = LastSocketErrno();
        errno = saved_errno;
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("net.socket"))
            << "listen failed: fd=" << fd << " backlog=" << backlog
            << " errno=" << saved_errno;
    }
    end_operation(); return result;
}
bool Socket::SetTcpNoDelay(SocketHandle fd) noexcept {
    if (!IsValidSocket(fd)) {
        errno = EBADF;
        return false;
    }
    const int enabled = 1;
    // Windows 的 setsockopt 第 4 参数是 `const char*`，Linux 是 `const void*`；
    // 统一显式转 `const char*`，两端都合法。
    return ::setsockopt(ToNative(fd), IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&enabled),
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
    if (!EnsureWinsock()) return {};
    const auto start = std::chrono::steady_clock::now();
    // step1: begin_operation 固化 fd 并记录读取消代际，close 与 accept 竞争时据此判定取消。
    const auto cancel_generation = m_read_cancel_generation.load(std::memory_order_acquire);
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return {};
    if (m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
        errno = ECANCELED;
        end_operation();
        return {};
    }
    for (;;) {
        // step2: 循环 accept4；EINTR 重试，EAGAIN 转入等待，其它错误结束操作返回空。
        sockaddr_storage storage{}; socklen_t length = sizeof(storage);
        // Linux 的 accept4 返回 int；Windows 的 accept 返回 64 位 SOCKET。
        // 统一提升为 SocketHandle 后再判断有效性，避免句柄高位截断。
#if defined(_WIN32)
        // Windows 没有 accept4；非阻塞标志由 FromFd → init_nonblock 的
        // FIONBIO 补齐，语义与 accept4(SOCK_NONBLOCK) 对齐。
        const SocketHandle accepted = static_cast<SocketHandle>(::accept(
            ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length));
#else
        const SocketHandle accepted = static_cast<SocketHandle>(::accept4(
            ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length,
            SOCK_CLOEXEC | SOCK_NONBLOCK));
#endif
        // step3: 先纠正内核非阻塞标志（否则 Hook 误判为用户意图而拒绝 park），再 FromFd 包装并记录调试事件。
        if (IsValidSocket(accepted)) {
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
        // 失败分支先固化错误码，之后再调用任何函数：Windows 的 accept 只写
        // WSAGetLastError()，errno 是旧值；直接比较 errno 会让非阻塞 accept
        // 永远进不了「暂无连接」分支（每次都当成系统错误返回空）。
        const int accept_error = LastSocketErrno();
        if (accept_error == EINTR) continue;
        if (accept_error != EAGAIN && accept_error != EWOULDBLOCK) {
            errno = accept_error;
            end_operation();
            return {};
        }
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
    if (!EnsureWinsock()) return false;
    // step1: begin_operation 固化 fd 并记录写取消代际，已取消则 ECANCELED 直接失败。
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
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
    // 失败分支先固化错误码：Windows 的 connect 只写 WSAGetLastError()，errno
    // 是旧值。且 Winsock 的非阻塞 connect 报 WSAEWOULDBLOCK（映射后落在
    // EAGAIN），POSIX 报 EINPROGRESS——两者都必须视为「连接进行中」，否则
    // 非阻塞 connect 会被判成立即失败。
    const int connect_error = LastSocketErrno();
#if defined(_WIN32)
    const bool connect_in_progress = connect_error == EINPROGRESS ||
                                     connect_error == EALREADY ||
                                     connect_error == EAGAIN;
#else
    const bool connect_in_progress = connect_error == EINPROGRESS ||
                                     connect_error == EALREADY;
#endif
    if (!connect_in_progress) {
        errno = connect_error;
#if GO2CPP_DEBUG_SOCKET
        record_connect(connect_error);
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
    const int so_result = ::getsockopt(ToNative(fd), SOL_SOCKET, SO_ERROR,
                                       reinterpret_cast<char*>(&error), &length);
    if (so_result != 0 || error != 0) {
        // getsockopt 本身失败：Windows 只写 WSAGetLastError()；成功时 Windows
        // 的 SO_ERROR 写回的是 Winsock 错误码（如 WSAECONNREFUSED=10061），
        // 不是 errno——两者都必须映射到 errno 域再交给上层。
#if defined(_WIN32)
        const int socket_error = so_result != 0
                                     ? WsaToErrno(platform::LastSocketErrorCode())
                                     : WsaToErrno(error);
#else
        const int socket_error = so_result != 0 ? errno : error;
#endif
        if (socket_error) errno = socket_error;
#if GO2CPP_DEBUG_SOCKET
        record_connect(socket_error != 0 ? socket_error : errno);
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
    if (!IsValidSocket(m_fd)) return true;
    if (m_closing) {
        lock.unlock();
        return wait_close_state(true);
    }
    const SocketHandle fd = m_fd;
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
    m_fd = kInvalidSocket; m_connected = false;
    m_fd_fast.store(kInvalidSocket, std::memory_order_release);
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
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
int Socket::wait_ready(SocketHandle fd, io::IOEvent event, Duration timeout,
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
    if (!IsValidSocket(fd)) { errno = EBADF; return EBADF; }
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
bool Socket::wait_or_retry(SocketHandle fd, io::IOEvent event, Duration& left,
                           std::chrono::steady_clock::time_point started,
                           std::uint64_t cancel_generation) {
    left = remaining(left, started);
    if (left.count() == 0 && left != Duration::max()) { errno = ETIMEDOUT; return false; }
    const int error = wait_ready(fd, event, left, cancel_generation);
    if (error != 0) { errno = error; return false; }
    left = remaining(left, started); return true;
}
SocketResult Socket::send_impl(SocketHandle fd, const msghdr* message, int flags,
                               Duration timeout, std::uint64_t cancel_generation) {
#if !defined(__linux__)
    // Windows：一次 sendmsg ↔ 一次 WSASendMsg（UDP 上就是一个数据报；多 iovec
    // 由 SendMsgOnce 一次提交，或在降级路径里按顺序合并成一个数据报）。
    // timeout == max 时 remaining() 直接返回 timeout、不读起点，与 Linux 分支
    // 一样省掉每包的 vDSO 时钟调用。
    const auto start = timeout == Duration::max()
        ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now();
    const SOCKET native = ToNative(fd);
    // 只有 IP 族的数据报/原始套接字才走扩展函数：其中 UDP 需要「一包一个
    // 数据报」的边界与来源地址；流式套接字用 WSASend/WSARecv 已完全等价，
    // AF_UNIX 走另一条 provider 路径（不保证支持 WSASendMsg/WSARecvMsg）。
    const bool prefer_extension =
        (m_family == AF_INET || m_family == AF_INET6) &&
        (m_type == SOCK_DGRAM || m_type == SOCK_RAW);
    // 扩展函数指针进程级解析一次；失败不报错，SendMsgOnce 自动走降级路径。
    ResolveWsaMsgFunctions(native);
    for (;;) {
        if (is_closing() || m_write_cancel_generation.load(std::memory_order_acquire) !=
                                cancel_generation) return {-1, ECANCELED};
        DWORD sent = 0;
        const int error =
            SendMsgOnce(native, *message, flags, prefer_extension, &sent);
        if (error == 0) return {static_cast<ssize_t>(sent), 0};
        if (error == WSAEINTR) continue;
        if (error != WSAEWOULDBLOCK) return {-1, WsaToErrno(error)};
        // 等待错误只能用返回值传递：WSAGetLastError 是线程局部，wait_ready
        // 内部 park 后可能换 OS 线程，不能沿用等待前的错误码。
        auto left = remaining(timeout, start);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
#else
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
#endif
}

SocketResult Socket::recv_impl(SocketHandle fd, msghdr* message, int flags,
                              Duration timeout,
                               std::uint64_t cancel_generation) {
#if !defined(__linux__)
    // Windows：一次 recvmsg ↔ 一次 WSARecvMsg。UDP 上它一次只返回一个完整
    // 数据报（消息边界与 Linux 一致）；缓冲区不足时 WSAEMSGSIZE 被归一成
    // 「成功 + msg_flags |= MSG_TRUNC + 已复制字节数」，见 RecvMsgOnce。
    const auto start = timeout == Duration::max()
        ? std::chrono::steady_clock::time_point{}
        : std::chrono::steady_clock::now();
    const SOCKET native = ToNative(fd);
    // 只有 IP 族的数据报/原始套接字才走扩展函数：其中 UDP 需要「一包一个
    // 数据报」的边界与来源地址；流式套接字用 WSASend/WSARecv 已完全等价，
    // AF_UNIX 走另一条 provider 路径（不保证支持 WSASendMsg/WSARecvMsg）。
    const bool prefer_extension =
        (m_family == AF_INET || m_family == AF_INET6) &&
        (m_type == SOCK_DGRAM || m_type == SOCK_RAW);
    ResolveWsaMsgFunctions(native);
    for (;;) {
        if (is_closing() || m_read_cancel_generation.load(std::memory_order_acquire) !=
                                cancel_generation) return {-1, ECANCELED};
        DWORD received = 0;
        const int error =
            RecvMsgOnce(native, *message, flags, prefer_extension, &received);
        if (error == 0) return {static_cast<ssize_t>(received), 0};
        if (error == WSAEINTR) continue;
        if (error != WSAEWOULDBLOCK) return {-1, WsaToErrno(error)};
        auto left = remaining(timeout, start);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kRead, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
#else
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
#endif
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return {-1, errno};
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
    SocketHandle fd = kInvalidSocket;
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return {-1, errno};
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return {-1, errno};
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return {-1, errno};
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
    SocketHandle fd = kInvalidSocket;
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

SocketResult Socket::recv_batch_impl(SocketHandle fd, RecvBatchEntry* entries,
                                    std::size_t count, int flags, Duration timeout,
                                     std::uint64_t cancel_generation) {
#if !defined(__linux__)
    // Windows 没有 recvmmsg：按 Linux 语义**循环 WSARecvMsg**，每个槽位收一个
    // 数据报（边界由 WSARecvMsg 保证），一次调用最多带走 count 个已就绪包。
    //
    // 与 Linux recvmmsg 对齐的三条语义：
    // 1. 非阻塞：内层循环只取「当前已到达」的数据报，遇到 WSAEWOULDBLOCK 立即
    //    停，不为了凑满 count 再等；一条都没收到时才按 timeout 等待后重试；
    // 2. 部分成功：收到 ≥1 个就返回已收条数（后续错误被吞掉），与内核
    //    recvmmsg 返回已处理条数一致；完全失败才返回 -1 + errno；
    // 3. 消息边界：每槽位独立 WSARecvMsg，一包一项，绝不把两个数据报拼进
    //    同一个槽位的缓冲区。
    // 性能差异：Linux 一次系统调用处理 count 条，这里是 count 次系统调用；
    // UDP 多队列高吞吐场景在 Windows 上会低于 Linux，这是已验证的已知代价。
    const auto started = std::chrono::steady_clock::now();
    const SOCKET native = ToNative(fd);
    // 只有 IP 族的数据报/原始套接字才走扩展函数：其中 UDP 需要「一包一个
    // 数据报」的边界与来源地址；流式套接字用 WSASend/WSARecv 已完全等价，
    // AF_UNIX 走另一条 provider 路径（不保证支持 WSASendMsg/WSARecvMsg）。
    const bool prefer_extension =
        (m_family == AF_INET || m_family == AF_INET6) &&
        (m_type == SOCK_DGRAM || m_type == SOCK_RAW);
    ResolveWsaMsgFunctions(native);
    for (;;) {
        if (is_closing() ||
            m_read_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return {-1, ECANCELED};
        }
        std::size_t received_count = 0;
        int failure = 0;
        while (received_count < count) {
            RecvBatchEntry& entry = entries[received_count];
            iovec vector{entry.data, entry.capacity};
            msghdr message{};
            message.msg_name = &entry.from;
            message.msg_namelen = sizeof(sockaddr_storage);
            message.msg_iov = &vector;
            message.msg_iovlen = 1;
            DWORD received = 0;
            const int error =
                RecvMsgOnce(native, message, flags, prefer_extension, &received);
            if (error == 0) {
                entry.received = static_cast<std::size_t>(received);
                entry.from_length = message.msg_namelen;
                ++received_count;
                continue;
            }
            if (error == WSAEINTR) continue;
            failure = error;
            break;
        }
        if (received_count > 0) return {static_cast<ssize_t>(received_count), 0};
        if (failure != WSAEWOULDBLOCK) return {-1, WsaToErrno(failure)};
        auto left = remaining(timeout, started);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kRead, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
#else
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
#endif
}

SocketResult Socket::send_batch(const SendBatchEntry* entries, std::size_t count, int flags,
                                Duration timeout) {
    if (entries == nullptr || count == 0 || count > kMaxBatch) return {-1, EINVAL};
    for (std::size_t index = 0; index < count; ++index) {
        if (entries[index].data == nullptr) return {-1, EINVAL};
    }
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    SocketHandle fd = kInvalidSocket;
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

SocketResult Socket::send_batch_impl(SocketHandle fd, const SendBatchEntry* entries,
                                    std::size_t count, int flags, Duration timeout,
                                     std::uint64_t cancel_generation) {
#if !defined(__linux__)
    // Windows 没有 sendmmsg：按 Linux 语义**循环 WSASendMsg**，一条 entry 一个
    // 数据报（UDP 边界由 WSASendMsg 保证）。
    //
    // 与 Linux sendmmsg 对齐的三条语义：
    // 1. 部分成功：返回**成功提交的条数**（可能小于 count），调用方按
    //    transferred 自行推进；不重试剩余部分——重试会把已经进入内核的数据报
    //    再发一遍；
    // 2. 第一条就 WSAEWOULDBLOCK 时用剩余预算等待可写，再重试整批；
    // 3. 消息边界：每 entry 独立 WSASendMsg，一包一次，绝不把两个数据报
    //    合并或拆分。
    // 性能差异：Linux 一次系统调用发 count 条，这里是 count 次系统调用。
    const auto started = std::chrono::steady_clock::now();
    const SOCKET native = ToNative(fd);
    // 只有 IP 族的数据报/原始套接字才走扩展函数：其中 UDP 需要「一包一个
    // 数据报」的边界与来源地址；流式套接字用 WSASend/WSARecv 已完全等价，
    // AF_UNIX 走另一条 provider 路径（不保证支持 WSASendMsg/WSARecvMsg）。
    const bool prefer_extension =
        (m_family == AF_INET || m_family == AF_INET6) &&
        (m_type == SOCK_DGRAM || m_type == SOCK_RAW);
    ResolveWsaMsgFunctions(native);
    for (;;) {
        if (is_closing() ||
            m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return {-1, ECANCELED};
        }
        std::size_t sent_count = 0;
        int failure = 0;
        while (sent_count < count) {
            const SendBatchEntry& entry = entries[sent_count];
            iovec vector{const_cast<void*>(entry.data), entry.length};
            msghdr message{};
            message.msg_name = const_cast<sockaddr*>(entry.to);
            message.msg_namelen = entry.to != nullptr ? entry.to_length : 0;
            message.msg_iov = &vector;
            message.msg_iovlen = 1;
            DWORD sent = 0;
            const int error =
                SendMsgOnce(native, message, flags, prefer_extension, &sent);
            if (error == 0) {
                ++sent_count;
                continue;
            }
            if (error == WSAEINTR) continue;
            failure = error;
            break;
        }
        if (sent_count > 0) return {static_cast<ssize_t>(sent_count), 0};
        if (failure != WSAEWOULDBLOCK) return {-1, WsaToErrno(failure)};
        auto left = remaining(timeout, started);
        if (left.count() == 0 && left != Duration::max()) return {-1, ETIMEDOUT};
        const int wait_error = wait_ready(fd, io::IOEvent::kWrite, left, cancel_generation);
        if (wait_error != 0) return {-1, wait_error};
    }
#else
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
#endif
}

SocketResult Socket::send_file(SocketHandle in_fd, off_t* offset, std::size_t count,
                               Duration timeout) {
#if !defined(_WIN32)
    // Windows 上 in_fd 是 CRT 文件描述符（_open），不是 SOCKET，不能过 IsValidSocket。
    if (!IsValidSocket(in_fd)) return {-1, EBADF};
#endif
    // 文件传输可能持续很久，整段调用都在屏蔽 SIGPIPE 的作用域内。
    ScopedSigpipeBlock sigpipe_block;
    (void)sigpipe_block;  // 仅靠析构恢复 SIGPIPE 掩码，变量本身不参与计算。
    if (count == 0) return {0, 0};
    const auto cancel_generation = m_write_cancel_generation.load(std::memory_order_acquire);
    SocketHandle fd = kInvalidSocket;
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

SocketResult Socket::send_file_impl(SocketHandle fd, SocketHandle in_fd, off_t* offset,
                                   std::size_t count, Duration timeout,
                                   std::uint64_t cancel_generation) {
#if defined(_WIN32)
    // Windows 没有 sendfile：用 CRT _read + Winsock send 循环兜底（64 KiB 一块）。
    // 之前返回 ENOSYS，导致静态文件「200 + 0 字节」（浏览器 IncompleteRead、页面无样式）。
    const auto started = std::chrono::steady_clock::now();
    if (offset != nullptr && ::_lseeki64(static_cast<int>(in_fd),
                                         static_cast<__int64>(*offset), SEEK_SET) < 0) {
        return {-1, errno};
    }
    std::size_t total = 0;
    std::vector<char> buffer(64 * 1024);
    while (total < count) {
        if (is_closing() ||
            m_write_cancel_generation.load(std::memory_order_acquire) != cancel_generation) {
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, ECANCELED};
        }
        const std::size_t want = (count - total) < buffer.size() ? (count - total) : buffer.size();
        const int got = ::_read(static_cast<int>(in_fd), buffer.data(),
                                static_cast<unsigned int>(want));
        if (got < 0) {
            if (errno == EINTR) continue;
            return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                             : SocketResult{-1, errno};
        }
        if (got == 0) return {static_cast<ssize_t>(total), 0};
        int sent_in_chunk = 0;
        while (sent_in_chunk < got) {
            const int n = ::send(ToNative(fd), buffer.data() + sent_in_chunk,
                                 got - sent_in_chunk, 0);
            if (n > 0) {
                sent_in_chunk += n;
                total += static_cast<std::size_t>(n);
                continue;
            }
            const int werr = WSAGetLastError();
            if (werr == WSAEINTR) continue;
            if (werr != WSAEWOULDBLOCK) {
                return total > 0 ? SocketResult{static_cast<ssize_t>(total), 0}
                                 : SocketResult{-1, EWOULDBLOCK};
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
    }
    return {static_cast<ssize_t>(total), 0};
#elif !defined(__linux__)
    (void)fd; (void)in_fd; (void)offset; (void)count; (void)timeout;
    (void)cancel_generation;
    return {-1, ENOSYS};
#else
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
#endif
}

AddressPtr Socket::local_address() const {
    SocketHandle fd = kInvalidSocket;
    if (!const_cast<Socket*>(this)->begin_operation(fd)) return {};
    sockaddr_storage storage{}; socklen_t length = sizeof(storage);
    const bool ok =
        ::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(&storage), &length) == 0;
    const auto address = ok ? Address::Create(reinterpret_cast<sockaddr*>(&storage), length) : AddressPtr{};
    const_cast<Socket*>(this)->end_operation();
    return address;
}
AddressPtr Socket::remote_address() const {
    SocketHandle fd = kInvalidSocket;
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
    m_recv_timeout.store(timeout.count(), std::memory_order_relaxed);
    FdManager::instance().set_timeout(fd, true, timeout);
    end_operation();
    return true;
}
bool Socket::set_send_timeout(Duration timeout) {
    // H-02：同 set_recv_timeout，0 与负数都拒绝；清除用 clear_send_timeout()。
    if (timeout.count() <= 0) return false;
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
    m_send_timeout.store(timeout.count(), std::memory_order_relaxed);
    FdManager::instance().set_timeout(fd, false, timeout);
    end_operation();
    return true;
}
bool Socket::set_option(int level, int option, const void* value, socklen_t length) {
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
    const bool result =
        ::setsockopt(ToNative(fd), level, option,
                     reinterpret_cast<const char*>(value), length) == 0;
    end_operation(); return result;
}
bool Socket::get_option(int level, int option, void* value, socklen_t* length) const {
    SocketHandle fd = kInvalidSocket; if (!const_cast<Socket*>(this)->begin_operation(fd)) return false;
    const bool result =
        ::getsockopt(ToNative(fd), level, option,
                     reinterpret_cast<char*>(value), length) == 0;
#if defined(_WIN32)
    // Winsock 的 getsockopt 失败只写 WSAGetLastError()：立刻映射回 errno，既满足
    // 「失败时 errno 已设置」的契约，也避免随后的 end_operation（关闭路径可能
    // closesocket）覆盖 WSA 错误码。
    if (!result) errno = WsaToErrno(platform::LastSocketErrorCode());
#endif
    const_cast<Socket*>(this)->end_operation(); return result;
}
// 发布读取消代际，并尽可能通知当前线程的 IOManager；代际检查覆盖跨线程调用。
bool Socket::cancel_read() noexcept {
    m_read_cancel_generation.fetch_add(1, std::memory_order_acq_rel);
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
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
    SocketHandle fd = kInvalidSocket; if (!begin_operation(fd)) return false;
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
    // 用 SocketHandle 版本设置复用：platform::SetReuseAddr(int) 在 Windows
    // 上会截断 64 位 SOCKET（见 SetReuseAddrForListen 注释）。
    (void)SetReuseAddrForListen(socket->fd());
    return socket->bind(*address) && socket->listen(backlog) ? socket : Socket::Ptr{};
}
Socket::Ptr ListenUDP(const std::string& host, std::uint16_t port) {
    auto address = ResolveUDPAddr(host, port); if (!address) return {};
    auto socket = Socket::CreateUDP(address->family()); return socket && socket->bind(*address) ? socket : Socket::Ptr{};
}

}  // namespace go2cpp::net
