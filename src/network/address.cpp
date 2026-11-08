/**
 * @file address.cpp
 * @brief 实现地址族构造与 IPv4/IPv6 掩码运算（纯地址层，零 go2cpp 运行时依赖）。
 * @details 本实现只复制 sockaddr，不持有 Socket；所有长度和前缀都会先校验，
 *          避免 Unix 路径、IPv6 scope 或掩码计算越界。
 *
 * ## 模块定位
 * `address.hpp` 的**纯函数部分**：地址族工厂与 IPv4/IPv6 子网运算。
 * 只复制 sockaddr，不持有 Socket；所有长度与前缀都先校验再运算。
 *
 * **DNS 解析不在本文件**：`Lookup()/LookupAny()/LookupAnyIPAddress()` 需要
 * `Scheduler::BlockingRegion` 与日志（H-04），已搬到 `address_resolve.cpp`，
 * 随 `go2cpp_network` 编译。因此本文件只剩 libc 依赖，可以单独构成
 * `go2cpp_net_addr`（见 `docs/modules/low-dependency-architecture.md`）。
 *
 * ## 本文件定义什么
 * - `Address::Create()` 的 family 分派与长度校验；
 * - 四个地址子类的构造、`to_string()`、端口与子网运算；
 * - `Address::operator<` / `operator==`。
 *
 * ## 阅读建议
 * 先看 `Create()` 的 family 分派与长度校验，再看 IPv4/IPv6 的掩码位运算。
 *
 * ## 边界与陷阱
 * - `UnixAddress` 的构造会校验 NUL 与填充字节，非法输入抛异常而非截断；
 * - IPv6 的 `%scope` 只接受十进制（`from_chars`），不解析接口名（如 `eth0`）。
 */
#include "go2cpp/network/address.hpp"

#include "go2cpp/platform/net_types.hpp"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace go2cpp::net {

/**
 * @brief 从系统 sockaddr 复制出正确的地址子类。
 *
 * ## 步骤
 * step1. 空指针或长度不足 `sa_family_t` -> 返回空；
 * step2. 按 `sa_family` 分派：AF_INET/AF_INET6 要求长度足够容纳完整结构；
 * step3. AF_UNIX 先校验长度区间，再**整块 memcpy 到临时 sockaddr_un**（不能直接解引用短缓冲）；
 * step4. 其它 family -> `UnknownAddress`（保留原始字节）。
 *
 * ## 安全要点
 * 所有分支都先校验 `length` 再访问字段：调用方可能给的是截断的缓冲区。
 */
Address::Ptr Address::Create(const sockaddr* address, socklen_t length) {
    if (!address || length < sizeof(sa_family_t)) return {};
    // step2: 按地址族分派，长度不足则落到 Unknown/空。
    switch (address->sa_family) {
        case AF_INET:
            if (length >= sizeof(sockaddr_in)) {
                const auto* value = reinterpret_cast<const sockaddr_in*>(address);
                return std::make_shared<IPv4Address>(value->sin_addr.s_addr,
                                                      ntohs(value->sin_port));
            }
            break;
        case AF_INET6:
            if (length >= sizeof(sockaddr_in6)) {
                const auto* value = reinterpret_cast<const sockaddr_in6*>(address);
                return std::make_shared<IPv6Address>(value->sin6_addr,
                                                      ntohs(value->sin6_port), value->sin6_scope_id);
            }
            break;
        case AF_UNIX:
            // sockaddr_un 的有效长度可以小于 sizeof(sockaddr_un)，调用方
            // 传入的缓冲区也可能恰好只有 length 字节，不能直接按整结构引用。
            if (length < offsetof(sockaddr_un, sun_path) || length > sizeof(sockaddr_un))
                return {};
            {
                // step3: 短缓冲不能整结构解引用，先复制到临时对象。
                sockaddr_un copied{};
                std::memcpy(&copied, address, length);
                return std::make_shared<UnixAddress>(copied, length);
            }
        default:
            break;
    }
    return std::make_shared<UnknownAddress>(address, length);
}

bool Address::operator<(const Address& other) const noexcept {
    if (family() != other.family()) return family() < other.family();
    const auto length = std::min(addr_len(), other.addr_len());
    const int compare = std::memcmp(addr(), other.addr(), length);
    return compare < 0 || (compare == 0 && addr_len() < other.addr_len());
}
bool Address::operator==(const Address& other) const noexcept {
    return family() == other.family() && addr_len() == other.addr_len() &&
           std::memcmp(addr(), other.addr(), addr_len()) == 0;
}

IPv4Address::IPv4Address(std::uint32_t address, std::uint16_t port) noexcept {
    m_addr.sin_family = AF_INET;
    m_addr.sin_addr.s_addr = address;
    m_addr.sin_port = htons(port);
}
std::shared_ptr<IPv4Address> IPv4Address::Create(const char* address, std::uint16_t port) {
    in_addr value{};
    if (!address || ::inet_pton(AF_INET, address, &value) != 1) return {};
    return std::make_shared<IPv4Address>(value.s_addr, port);
}
int IPv4Address::family() const noexcept { return AF_INET; }
const sockaddr* IPv4Address::addr() const noexcept { return reinterpret_cast<const sockaddr*>(&m_addr); }
sockaddr* IPv4Address::addr() noexcept { return reinterpret_cast<sockaddr*>(&m_addr); }
socklen_t IPv4Address::addr_len() const noexcept { return sizeof(m_addr); }
std::string IPv4Address::to_string() const {
    char buffer[INET_ADDRSTRLEN]{};
    ::inet_ntop(AF_INET, &m_addr.sin_addr, buffer, sizeof(buffer));
    return std::string(buffer) + ":" + std::to_string(port());
}
std::uint16_t IPv4Address::port() const noexcept { return ntohs(m_addr.sin_port); }
void IPv4Address::set_port(std::uint16_t value) noexcept { m_addr.sin_port = htons(value); }
IPAddress::Ptr IPv4Address::broadcast_address(std::uint32_t prefix_len) const {
    if (prefix_len > 32) return {};
    const std::uint32_t host = ntohl(m_addr.sin_addr.s_addr);
    const std::uint32_t mask = prefix_len == 0 ? 0U : 0xffffffffU << (32 - prefix_len);
    return std::make_shared<IPv4Address>(htonl(host | ~mask), port());
}
IPAddress::Ptr IPv4Address::network_address(std::uint32_t prefix_len) const {
    if (prefix_len > 32) return {};
    const std::uint32_t host = ntohl(m_addr.sin_addr.s_addr);
    const std::uint32_t mask = prefix_len == 0 ? 0U : 0xffffffffU << (32 - prefix_len);
    return std::make_shared<IPv4Address>(htonl(host & mask), port());
}
IPAddress::Ptr IPv4Address::subnet_mask(std::uint32_t prefix_len) const {
    if (prefix_len > 32) return {};
    const std::uint32_t mask = prefix_len == 0 ? 0U : 0xffffffffU << (32 - prefix_len);
    return std::make_shared<IPv4Address>(htonl(mask), port());
}

IPv6Address::IPv6Address(const in6_addr& address, std::uint16_t port, std::uint32_t scope) noexcept {
    m_addr.sin6_family = AF_INET6;
    m_addr.sin6_addr = address;
    m_addr.sin6_port = htons(port);
    m_addr.sin6_scope_id = scope;
}
/**
 * @brief 解析 IPv6 字面量（支持 `%scope` 后缀）。
 *
 * ## 步骤
 * step1. 空指针 -> 空结果；
 * step2. 找 `%`，把 scope 文本校验为纯十进制并用 `from_chars` 解析；
 * step3. 去掉 scope 后缀后用 `inet_pton(AF_INET6)` 解析地址；
 * step4. 任一失败返回空（不构造半个地址）。
 */
std::shared_ptr<IPv6Address> IPv6Address::Create(const char* address, std::uint16_t port) {
    if (!address) return {};
    std::string value(address);
    std::uint32_t scope = 0;
    const auto percent = value.find('%');
    if (percent != std::string::npos) {
        const std::string_view scope_text(value.data() + percent + 1,
                                          value.size() - percent - 1);
        if (scope_text.empty()) return {};
        for (const unsigned char character : scope_text)
            if (character < '0' || character > '9') return {};
        const auto parsed = std::from_chars(scope_text.data(),
                                            scope_text.data() + scope_text.size(), scope);
        if (parsed.ec != std::errc{} || parsed.ptr != scope_text.data() + scope_text.size())
            return {};
        value.resize(percent);
    }
    in6_addr parsed{};
    if (::inet_pton(AF_INET6, value.c_str(), &parsed) != 1) return {};
    return std::make_shared<IPv6Address>(parsed, port, scope);
}
int IPv6Address::family() const noexcept { return AF_INET6; }
const sockaddr* IPv6Address::addr() const noexcept { return reinterpret_cast<const sockaddr*>(&m_addr); }
sockaddr* IPv6Address::addr() noexcept { return reinterpret_cast<sockaddr*>(&m_addr); }
socklen_t IPv6Address::addr_len() const noexcept { return sizeof(m_addr); }
std::string IPv6Address::to_string() const {
    char buffer[INET6_ADDRSTRLEN]{};
    ::inet_ntop(AF_INET6, &m_addr.sin6_addr, buffer, sizeof(buffer));
    std::string result = "[" + std::string(buffer);
    if (m_addr.sin6_scope_id) result += "%" + std::to_string(m_addr.sin6_scope_id);
    return result + "]:" + std::to_string(port());
}
std::uint16_t IPv6Address::port() const noexcept { return ntohs(m_addr.sin6_port); }
void IPv6Address::set_port(std::uint16_t value) noexcept { m_addr.sin6_port = htons(value); }
IPAddress::Ptr IPv6Address::broadcast_address(std::uint32_t prefix_len) const {
    if (prefix_len > 128) return {};
    auto result = std::make_shared<IPv6Address>(*this);
    for (std::uint32_t bit = prefix_len; bit < 128; ++bit)
        result->m_addr.sin6_addr.s6_addr[bit / 8] |= static_cast<unsigned char>(1U << (7 - bit % 8));
    return result;
}
IPAddress::Ptr IPv6Address::network_address(std::uint32_t prefix_len) const {
    if (prefix_len > 128) return {};
    auto result = std::make_shared<IPv6Address>(*this);
    for (std::uint32_t bit = prefix_len; bit < 128; ++bit)
        result->m_addr.sin6_addr.s6_addr[bit / 8] &= static_cast<unsigned char>(~(1U << (7 - bit % 8)));
    return result;
}
IPAddress::Ptr IPv6Address::subnet_mask(std::uint32_t prefix_len) const {
    if (prefix_len > 128) return {};
    in6_addr mask{};
    for (std::uint32_t bit = 0; bit < prefix_len; ++bit)
        mask.s6_addr[bit / 8] |= static_cast<unsigned char>(1U << (7 - bit % 8));
    return std::make_shared<IPv6Address>(mask, port(), m_addr.sin6_scope_id);
}

/**
 * @brief 从路径构造 Unix 地址（文件系统或抽象命名空间）。
 *
 * ## 步骤
 * step1. 判断是否抽象命名空间（首字节 NUL）；
 * step2. 按类型校验长度与 NUL：抽象 <= capacity，文件系统 < capacity 且内部无 NUL；
 * step3. `memcpy` 路径并计算 `m_length`（文件系统路径 +1 给结尾 NUL）。
 *
 * ## 失败语义
 * 路径过长/含内部 NUL 抛 `std::length_error`/`std::invalid_argument`（不静默截断）；
 * `_WIN32` 下抽象命名空间（首字节 NUL）直接抛 `std::invalid_argument`——Windows 的
 * `AF_UNIX` 只支持文件系统路径，宁可构造失败也不产出 `bind` 必然报错的地址。
 */
UnixAddress::UnixAddress(const std::string& path) : m_path(path) {
    m_addr.sun_family = AF_UNIX;
    const bool abstract = !path.empty() && path.front() == '\0';
    const std::size_t path_capacity = sizeof(m_addr.sun_path);
    if (abstract) {
#if defined(_WIN32)
        // Windows 的 AF_UNIX 只支持 NUL 结尾的文件系统路径，没有 Linux 抽象
        // 命名空间。明确拒绝，而不是编出一个 bind 必然失败的半成品地址。
        throw std::invalid_argument(
            "abstract unix socket namespace is not supported on Windows");
#else
        // 抽象命名空间中的首个 NUL 本身占用 sun_path 的一个字节。
        if (path.size() > path_capacity) throw std::length_error("unix abstract path too long");
#endif
    } else {
        if (path.find('\0') != std::string::npos)
            throw std::invalid_argument("unix filesystem path contains NUL");
        // 文件系统路径还需要一个结尾 NUL，因此最多可放 capacity - 1 字节。
        if (path.size() >= path_capacity) throw std::length_error("unix path too long");
    }
    if (!path.empty()) std::memcpy(m_addr.sun_path, path.data(), path.size());
    m_length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size() + (abstract ? 0 : 1));
}
UnixAddress::UnixAddress(const sockaddr_un& address, socklen_t length) : m_addr(address) {
    if (address.sun_family != AF_UNIX ||
        length < offsetof(sockaddr_un, sun_path) || length > sizeof(m_addr))
        throw std::invalid_argument("invalid sockaddr_un length");
    m_length = length;
    const std::size_t size = m_length > offsetof(sockaddr_un, sun_path)
        ? m_length - offsetof(sockaddr_un, sun_path) : 0;
    const std::size_t bounded_size = std::min(size, sizeof(m_addr.sun_path));
    m_path.assign(m_addr.sun_path, m_addr.sun_path + bounded_size);
#if defined(_WIN32)
    // 同前：Windows 不接受抽象命名空间地址（防御系统调用方传入）。
    if (!m_path.empty() && m_path.front() == '\0')
        throw std::invalid_argument(
            "abstract unix socket namespace is not supported on Windows");
#endif
    if (!m_path.empty() && m_path.front() != '\0') {
        const auto nul = m_path.find('\0');
        if (nul != std::string::npos) {
            // 文件系统命名空间允许一个结尾 NUL，但 NUL 后不能夹带
            // 非填充字节，否则地址的二进制长度与可见路径不一致。
            for (std::size_t i = nul + 1; i < m_path.size(); ++i)
                if (m_path[i] != '\0') throw std::invalid_argument("invalid unix path padding");
            m_path.resize(nul);
        }
    }
}
int UnixAddress::family() const noexcept { return AF_UNIX; }
const sockaddr* UnixAddress::addr() const noexcept { return reinterpret_cast<const sockaddr*>(&m_addr); }
sockaddr* UnixAddress::addr() noexcept { return reinterpret_cast<sockaddr*>(&m_addr); }
socklen_t UnixAddress::addr_len() const noexcept { return m_length; }
std::string UnixAddress::to_string() const { return m_path; }

UnknownAddress::UnknownAddress(const sockaddr* address, socklen_t length) {
    m_length = std::min<socklen_t>(length, sizeof(m_addr));
    if (address && m_length) std::memcpy(&m_addr, address, m_length);
}
int UnknownAddress::family() const noexcept { return m_addr.ss_family; }
const sockaddr* UnknownAddress::addr() const noexcept { return reinterpret_cast<const sockaddr*>(&m_addr); }
sockaddr* UnknownAddress::addr() noexcept { return reinterpret_cast<sockaddr*>(&m_addr); }
socklen_t UnknownAddress::addr_len() const noexcept { return m_length; }
std::string UnknownAddress::to_string() const { return "UnknownAddress[family=" + std::to_string(family()) + "]"; }

}  // namespace go2cpp::net
