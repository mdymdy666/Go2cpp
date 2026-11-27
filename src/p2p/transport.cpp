/**
 * @file transport.cpp
 * @brief POSIX UDP 传输实现与本机地址枚举。
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "go2cpp/p2p/transport.hpp"

#include "go2cpp/platform/last_error.hpp"  // LastSocketErrorCode / LastErrorMessage
#include "go2cpp/platform/net_types.hpp"  // pollfd/poll（Windows → WSAPoll）
#include "go2cpp/platform/socket_compat.hpp"  // socket 创建/选项/关闭/等待
#if !defined(_WIN32)
#include <ifaddrs.h>  // Windows 侧用 GetAdaptersAddresses，见 EnumerateLocalAddresses
#include <net/if.h>
#endif
#include <fcntl.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <climits>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
// Windows 没有 <ifaddrs.h>：本地地址枚举用 GetAdaptersAddresses（iphlpapi）。
// 这是唯一官方等价的「枚举本机接口地址」API；GetAdaptersInfo 已过时且不支持 IPv6。
#include <iphlpapi.h>
#include <ipifcons.h>  // IF_TYPE_SOFTWARE_LOOPBACK
#endif

namespace go2cpp::p2p {
namespace {

int ToPollTimeout(std::chrono::milliseconds timeout) noexcept {
    if (timeout.count() < 0) {
        return -1;
    }
    if (timeout.count() > static_cast<long long>(INT_MAX)) {
        return INT_MAX;
    }
    return static_cast<int>(timeout.count());
}

std::string SocketErrorText(const std::string& what, int error_number) {
    // 跨平台：Windows 的 socket 错误在 WSAGetLastError，strerror(errno) 只会
    // 打印 "No error"（tunnel 已踩过同一坑，2026-11-11）。
    return what + " 失败: " + platform::LastErrorMessage(error_number);
}

}  // namespace

UdpTransport::UdpTransport(UdpTransportConfig config) : m_config(std::move(config)) {}

UdpTransport::~UdpTransport() { Stop(); }

void UdpTransport::Stop() noexcept {
    std::lock_guard<std::mutex> lock(m_local_mutex);
    if (m_fd >= 0) {
        // socket 在 Windows 上必须 closesocket；::close 对 SOCKET 无效。
        platform::CloseSocket(static_cast<SocketHandle>(m_fd));
        m_fd = -1;
    }
}

bool UdpTransport::Start(std::string* error) {
    if (m_fd >= 0) {
        return true;
    }
    Endpoint bind_endpoint = m_config.bind_endpoint;
    if (!bind_endpoint.valid()) {
        bind_endpoint = Endpoint::Wildcard(0);
    }
    int family = bind_endpoint.family();
    if (family != AF_INET && family != AF_INET6) {
        if (error != nullptr) {
            *error = "不支持的绑定地址族: " + std::to_string(static_cast<int>(family));
        }
        return false;
    }
    // platform::CreateSocket 内部处理 SOCK_CLOEXEC（POSIX）与「句柄不可继承」
    // （Windows）。本模块的 m_fd 仍是历史接口的 int；Windows 的 SOCKET 是 64 位，
    // 这里显式收窄与既有代码一致——Windows 下句柄模型迁移不在本次范围。
    const int fd = static_cast<int>(platform::CreateSocket(family, SOCK_DGRAM, 0));
    if (fd < 0) {
        if (error != nullptr) {
            *error = SocketErrorText("socket", errno);
        }
        return false;
    }
    // 只对「固定端口」启用 SO_REUSEADDR。bind 端口 0 时由内核分配 ephemeral
    // 端口，复用没有任何收益；而 Linux 上两个都设了 SO_REUSEADDR 的 UDP
    // socket 可以绑到同一个 127.0.0.1:<ephemeral> 端口，于是两个独立客户端
    // 共用一个源端点——中继服务器按 TURN 5-tuple 记账时会把第二个 Allocate
    // 当成 existing 刷新，只保留一个 allocation（p2p_test_relay_stop 的
    // 「101 个 client 只记 100」真因）。
    if (m_config.reuse_address && bind_endpoint.port() != 0) {
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(fd),
                                           SOL_SOCKET, SO_REUSEADDR, 1);
    }
    if (family == AF_INET6) {
        // 显式绑定 IPv6 端点时只收 v6，避免 v4-mapped 地址混进候选。
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(fd),
                                           IPPROTO_IPV6, IPV6_V6ONLY, 1);
    }
    if (m_config.receive_buffer_bytes > 0) {
        const int bytes = static_cast<int>(std::min<std::size_t>(
            m_config.receive_buffer_bytes, static_cast<std::size_t>(INT_MAX)));
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(fd),
                                           SOL_SOCKET, SO_RCVBUF, bytes);
    }
    if (m_config.send_buffer_bytes > 0) {
        const int bytes = static_cast<int>(std::min<std::size_t>(
            m_config.send_buffer_bytes, static_cast<std::size_t>(INT_MAX)));
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(fd),
                                           SOL_SOCKET, SO_SNDBUF, bytes);
    }
    if (::bind(fd, bind_endpoint.sockaddr_ptr(), bind_endpoint.sockaddr_length()) != 0) {
        const int saved = platform::LastSocketErrorCode();
        platform::CloseSocket(static_cast<SocketHandle>(fd));
        if (error != nullptr) {
            *error = SocketErrorText("bind " + bind_endpoint.ToString(), saved);
        }
        return false;
    }
    sockaddr_storage local{};
    socklen_t local_length = sizeof(local);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &local_length) != 0) {
        const int saved = platform::LastSocketErrorCode();
        platform::CloseSocket(static_cast<SocketHandle>(fd));
        if (error != nullptr) {
            *error = SocketErrorText("getsockname", saved);
        }
        return false;
    }
    m_fd = fd;
    m_local = Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&local), local_length);
    return true;
}

bool UdpTransport::SendTo(const Endpoint& destination, const void* data, std::size_t length) {
    if (m_fd < 0 || !destination.valid()) {
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = length;
    // UDP 一次 sendto 就是一条数据报，不能拆包；这里只在 EINTR 上重试。
    for (;;) {
        const ssize_t sent = platform::SendTo(
            static_cast<SocketHandle>(m_fd), bytes, remaining, 0,
            destination.sockaddr_ptr(), destination.sockaddr_length());
        if (sent < 0) {
            // 跨平台错误域：Windows 的 socket 错误在 WSAGetLastError，`errno`
            // 在该路径上可能是陈旧值（甚至 0）。EINTR 判据也必须是平台语义
            // （Windows 是 WSAEINTR）。
            const int send_code = platform::LastSocketErrorCode();
            if (platform::IsInterrupted(send_code) || send_code == EINTR) {
                continue;
            }
            return false;
        }
        return static_cast<std::size_t>(sent) == length;
    }
}

/**
 * @brief 带超时接收一个 UDP 数据报，并回填来源地址。
 *
 * @param source [out] 来源端点，可为 nullptr 表示不关心；成功时写入，失败/超时时保持原值。
 * @param buffer [out] 接收缓冲区，不可为 nullptr；capacity 为可用字节数。
 * @param capacity [in] 缓冲区容量字节，必须 >0；超出部分的数据报会被内核截断。
 * @param timeout [in] 等待上限毫秒；负值按 poll 的无限等待处理，0 为非阻塞探测。
 *
 * @return
 * - >0：收到的字节数——调用方**必须**只使用前 n 字节；
 * - 0：超时或 EINTR——调用方**必须**判断自己的 deadline 后决定是否续等，不要当 EOF；
 * - -1：套接字错误——调用方**必须**停止使用该 transport。
 *
 * ## 定位
 * 所有 P2P 收包路径的唯一系统调用点（STUN/TURN/数据/keepalive 共用）。
 * 把「超时」返回成 -1 会让上层把正常空闲当连接断开。
 *
 * ## 步骤
 * step1. 校验 fd；
 * step2. poll 等待 POLLIN，超时返回 0，EINTR 也返回 0；
 * step3. recvfrom 读取一个数据报；
 * step4. EAGAIN/EWOULDBLOCK/EINTR 统一返回 0；
 * step5. 成功时回填来源地址并返回字节数。
 *
 * ## 并发/失败语义
 * - 调用约束：同一 fd 可多线程并发 recvfrom（内核串行化），但 m_local 由锁保护。
 * - 原子性：单数据报接收原子；截断由内核完成且无错误提示。
 * - 失败语义：不抛异常；-1 表示 fd 级错误。
 * - 不变量：返回 >0 时 source 已写入有效端点（当 source 非空）。
 */
int UdpTransport::RecvFrom(Endpoint* source, void* buffer, std::size_t capacity,
                           std::chrono::milliseconds timeout) {
    if (m_fd < 0) {
        return -1;
    }
    // socket 等待统一走 platform::WaitSocket：Windows 侧是 WSAPoll。
    // 注意 POLLIN 在 Windows 上数值不同（0x0300），只能按宏名比较。
    const int rc = platform::WaitSocket(static_cast<SocketHandle>(m_fd), POLLIN,
                                        ToPollTimeout(timeout));
    if (rc == 0) {
        return 0;
    }
    if (rc < 0) {
        const int wait_code = platform::LastSocketErrorCode();
        if (platform::IsInterrupted(wait_code) || wait_code == EINTR) {
            return 0;
        }
#if defined(_WIN32)
        // WSAPoll 也会报 ICMP 引发的 WSAECONNRESET；同样按「无数据」处理。
        if (wait_code == WSAECONNRESET || wait_code == WSAECONNREFUSED) {
            return 0;
        }
#endif
        return -1;
    }
    sockaddr_storage address{};
    socklen_t address_length = sizeof(address);
    const ssize_t received = platform::RecvFrom(
        static_cast<SocketHandle>(m_fd), buffer, capacity, 0,
        reinterpret_cast<sockaddr*>(&address), &address_length);
    if (received < 0) {
        const int error_code = platform::LastSocketErrorCode();
#if defined(_WIN32)
        // Windows 的 UDP 是「有状态」的：向未监听端口发包后收到 ICMP port
        // unreachable，**下一次 recvfrom 会直接返回 WSAECONNRESET(10054)**
        // （WSAECONNREFUSED(10061) 同理）。这不是接收失败，只是那个目标不可达。
        // 必须当「无数据」跳过：否则一个不可达候选就终止整个打洞循环
        // （实测 p2p_test_p2p 的 A 端因为多了一个 127.0.0.1:9 的黑洞候选而失败，
        //  Linux 上不会，因为 Linux 的 UDP recvfrom 不因 ICMP 报错）。
        if (error_code == WSAECONNRESET || error_code == WSAECONNREFUSED) {
            return 0;
        }
#endif
        if (platform::IsWouldBlock(error_code) ||
            platform::IsInterrupted(error_code) ||
            error_code == EAGAIN || error_code == EWOULDBLOCK ||
            error_code == EINTR) {
            return 0;
        }
        return -1;
    }
    if (source != nullptr) {
        *source = Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&address), address_length);
    }
    return static_cast<int>(received);
}

Endpoint UdpTransport::LocalEndpoint() const {
    std::lock_guard<std::mutex> lock(m_local_mutex);
    return m_local;
}

bool UdpTransport::SetReceiveBufferSize(std::size_t bytes) {
    if (m_fd < 0) {
        return false;
    }
    const int size = static_cast<int>(
        std::min<std::size_t>(bytes, static_cast<std::size_t>(INT_MAX)));
    return platform::SetSocketOptionInt(static_cast<SocketHandle>(m_fd),
                                        SOL_SOCKET, SO_RCVBUF, size);
}

#if defined(_WIN32)
/**
 * @brief 枚举本机可用单播地址（Windows 实现：`GetAdaptersAddresses`）。
 *
 * @param port [in] 附加到每个端点的端口；0 表示不指定（合法）。
 * @param include_loopback [in] 为 true 时保留回环接口地址。
 *
 * @return
 * - 非空：IPv4 在前、IPv6 在后的**去重**列表——调用方（ICE 候选收集）可直接
 *   逐个构造 host candidate；
 * - 空：Win32 调用失败或没有可用地址——调用方**不要**把它当致命错误，应由
 *   STUN 反射地址兜底。
 *
 * ## 定位
 * ICE 本地候选的唯一来源。POSIX 侧等价函数在 `#else` 分支，两者必须保证
 * 「同一台机器列出的地址集合相同」，否则跨平台互通时的候选对不上。
 * 错了会导致打洞永远失败（候选里缺了真实出口地址）。
 *
 * ## 与 POSIX 实现的差异（不是等价物，是语义映射）
 * 1. `IfOperStatusUp` 对应 `IFF_UP`；Windows 没有 `ifa_flags` 位掩码；
 * 2. `IF_TYPE_SOFTWARE_LOOPBACK` 对应 `IFF_LOOPBACK`；
 * 3. `GetAdaptersAddresses` 按适配器返回链表，需先按 `ERROR_BUFFER_OVERFLOW`
 *    扩容重试（两次调用之间适配器数量可能变化），最多 3 次；
 * 4. 仍需剔除 `INADDR_ANY`、`in6addr_any` 与链路本地 IPv6（fe80::/10）——
 *    它们不能作为 ICE host candidate。
 *
 * ## 步骤
 * step1. 用 16 KiB 初始缓冲调用 GetAdaptersAddresses，按需扩容（≤3 次）；
 * step2. 任一错误直接返回空列表（不抛异常）；
 * step3. 遍历适配器，跳过非 Up 与非回环过滤；
 * step4. 遍历单播地址，按 family 收集并去重；
 * step5. IPv4 在前、IPv6 在后拼接返回。
 *
 * ## 并发/失败语义
 * - 调用约束：纯函数，无共享状态，可多线程并发调用；
 * - 原子性：无——每次调用独立分配缓冲；
 * - 失败语义：返回空 vector（不抛异常）；`port` 非法值（>65535 由 uint16_t
 *   保证）不会出现；
 * - 不变量：返回项一定 `Endpoint::valid()` 且去重。
 */
std::vector<Endpoint> EnumerateLocalAddresses(std::uint16_t port, bool include_loopback) {
    std::vector<Endpoint> ipv4;
    std::vector<Endpoint> ipv6;
    // step1: 预留 16 KiB（经验值：常见机器 4~8 个适配器远小于此），按需扩容。
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16U * 1024U;
    std::vector<std::uint8_t> storage(size);
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3; ++attempt) {
        rc = ::GetAdaptersAddresses(
            AF_UNSPEC, flags, nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
        if (rc != ERROR_BUFFER_OVERFLOW) {
            break;
        }
        storage.resize(size);
    }
    // step2: 失败即空（调用方用 STUN 反射地址兜底）。
    if (rc != NO_ERROR) {
        return {};
    }
    const auto* adapter =
        reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(storage.data());
    // step3: 只看 Up 的适配器；回环按参数过滤。
    for (; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        const bool is_loopback = adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
        if (is_loopback && !include_loopback) {
            continue;
        }
        // step4: 每条单播地址都要剔除「不可作为候选」的地址。
        for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress;
             unicast != nullptr; unicast = unicast->Next) {
            const LPSOCKADDR address = unicast->Address.lpSockaddr;
            if (address == nullptr || unicast->Address.iSockaddrLength == 0) {
                continue;
            }
            const sa_family_t family = address->sa_family;
            if (family == AF_INET) {
                const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
                if (v4->sin_addr.s_addr == htonl(INADDR_ANY)) {
                    continue;
                }
                Endpoint endpoint = Endpoint::FromSockaddr(
                    address, static_cast<socklen_t>(unicast->Address.iSockaddrLength));
                if (!endpoint.valid()) {
                    continue;
                }
                const Endpoint with_port = endpoint.WithPort(port);
                if (std::find(ipv4.begin(), ipv4.end(), with_port) == ipv4.end()) {
                    ipv4.push_back(with_port);
                }
            } else if (family == AF_INET6) {
                const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
                if (IN6_IS_ADDR_UNSPECIFIED(&v6->sin6_addr) ||
                    IN6_IS_ADDR_LINKLOCAL(&v6->sin6_addr)) {
                    continue;
                }
                Endpoint endpoint = Endpoint::FromSockaddr(
                    address, static_cast<socklen_t>(unicast->Address.iSockaddrLength));
                if (!endpoint.valid()) {
                    continue;
                }
                const Endpoint with_port = endpoint.WithPort(port);
                if (std::find(ipv6.begin(), ipv6.end(), with_port) == ipv6.end()) {
                    ipv6.push_back(with_port);
                }
            }
        }
    }
    // step5: IPv4 在前，IPv6 在后（与 POSIX 实现顺序一致，便于对拍）。
    std::vector<Endpoint> result;
    result.reserve(ipv4.size() + ipv6.size());
    result.insert(result.end(), ipv4.begin(), ipv4.end());
    result.insert(result.end(), ipv6.begin(), ipv6.end());
    return result;
}

#else  // POSIX：原 getifaddrs 实现，逐字保留（Linux 行为零回归）
std::vector<Endpoint> EnumerateLocalAddresses(std::uint16_t port, bool include_loopback) {
    std::vector<Endpoint> ipv4;
    std::vector<Endpoint> ipv6;
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) != 0) {
        return {};
    }
    for (const ifaddrs* current = interfaces; current != nullptr; current = current->ifa_next) {
        if (current->ifa_addr == nullptr || current->ifa_name == nullptr) {
            continue;
        }
        const unsigned int flags = current->ifa_flags;
        if ((flags & IFF_UP) == 0U) {
            continue;
        }
        const bool is_loopback = (flags & IFF_LOOPBACK) != 0U;
        if (is_loopback && !include_loopback) {
            continue;
        }
        const sa_family_t family = current->ifa_addr->sa_family;
        if (family == AF_INET) {
            const auto* address = reinterpret_cast<const sockaddr_in*>(current->ifa_addr);
            Endpoint endpoint = Endpoint::FromSockaddr(current->ifa_addr,
                                                       static_cast<socklen_t>(sizeof(sockaddr_in)));
            if (!endpoint.valid() || address->sin_addr.s_addr == htonl(INADDR_ANY)) {
                continue;
            }
            const Endpoint with_port = endpoint.WithPort(port);
            if (std::find(ipv4.begin(), ipv4.end(), with_port) == ipv4.end()) {
                ipv4.push_back(with_port);
            }
        } else if (family == AF_INET6) {
            const auto* address = reinterpret_cast<const sockaddr_in6*>(current->ifa_addr);
            if (IN6_IS_ADDR_UNSPECIFIED(&address->sin6_addr) ||
                IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr)) {
                continue;
            }
            Endpoint endpoint = Endpoint::FromSockaddr(current->ifa_addr,
                                                       static_cast<socklen_t>(sizeof(sockaddr_in6)));
            if (!endpoint.valid()) {
                continue;
            }
            const Endpoint with_port = endpoint.WithPort(port);
            if (std::find(ipv6.begin(), ipv6.end(), with_port) == ipv6.end()) {
                ipv6.push_back(with_port);
            }
        }
    }
    ::freeifaddrs(interfaces);
    std::vector<Endpoint> result;
    result.reserve(ipv4.size() + ipv6.size());
    result.insert(result.end(), ipv4.begin(), ipv4.end());
    result.insert(result.end(), ipv6.begin(), ipv6.end());
    return result;
}

#endif  // _WIN32

}  // namespace go2cpp::p2p
