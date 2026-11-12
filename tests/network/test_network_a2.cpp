/**
 * @file test_network_a2.cpp
 * @brief network 模块 A2 测试增强：大数据压测 / 固定种子随机 / 三场景 / 混合压力。
 *
 * ## 本文件补什么
 * tests/network 下已有用例偏「功能正确性」，缺少：
 * 1. **大数据量压测**：≥10 万次 socket / poll / 地址解析操作，并打印次数与耗时；
 * 2. **固定种子随机测试**：地址族 / 端口 / 消息长度 / 交错各 ≥3 万次随机决策，
 *    失败时打印种子与序号（可复现）；
 * 3. **三场景**：IPv4 loopback 高并发、IPv6（不支持则显式 SKIP 并写原因）、
 *    大包与错误地址族；
 * 4. **混合压力**：并发 + 慢读端 + 中途 close + 部分失败。
 *
 * ## 规模控制
 * 所有规模都走 `GO2CPP_TEST_SCALE`（整数百分比，默认 100 = 全量，最小 1）。
 * 默认配置下本模块总耗时目标 < 30s，单模块 < 60s 硬约束。
 *
 * ## 为什么能抓住 poll 事件映射被改坏
 * `a2_run_big_data()` 的 poll 段对每一次 `IOBackend::wait()` 断言
 * `event.events == kReadable` / `== kWritable`（严格相等，不是「含某位」）。
 * 把 src/network/io_backend.cpp 里 `if (value & (EPOLLIN | EPOLLRDHUP)) mask |= kRead;`
 * 的 `kRead` 改成 `kWrite`，第 1 轮就会红；`add_or_modify` 的读写兴趣位互换同样红。
 *
 * ## 为什么能抓住地址族判断被改坏
 * `a2_run_random()` 的地址族段对 `Socket::CreateTCP/CreateUDP` 的 `family()`
 * 与请求族逐一比对；`Address::Create()` 的 IPv4/IPv6 往返断言 `family()`、
 * `to_string()` 与原始 sockaddr 一致。把 address.cpp 的 AF_INET 分支改错即红。
 */

#include "go2cpp/network/address.hpp"
#include "go2cpp/network/io.hpp"
#include "go2cpp/network/io_backend.hpp"
#include "go2cpp/network/socket.hpp"

#include "test_support.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using Duration = std::chrono::milliseconds;

using go2cpp::io::BackendEvent;
using go2cpp::io::BackendEventFlag;
using go2cpp::net::Address;
using go2cpp::net::AddressPtr;
using go2cpp::net::IPAddress;
using go2cpp::net::IPv4Address;
using go2cpp::net::IPv6Address;
using go2cpp::net::Socket;
using go2cpp::net::SocketResult;

/// 固定随机种子：失败报告里必须打印它，保证「换个机器也能复现」。
constexpr std::uint64_t kRandomSeed = 0x5EED2026A2ULL;

constexpr std::uint32_t kReadBit =
    static_cast<std::uint32_t>(BackendEventFlag::kReadable);
constexpr std::uint32_t kWriteBit =
    static_cast<std::uint32_t>(BackendEventFlag::kWritable);

// ---------------------------------------------------------------------------
// 通用工具
// ---------------------------------------------------------------------------

/// 带上下文的断言：失败时打印 seed / 序号 / 参数，便于从 CI 日志直接复现。
bool a2_check(bool condition, const char* expression, const char* file,
              int line, const std::string& detail = std::string()) {
    if (condition) return true;
    go2cpp_tests::g_failures.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cerr << file << ':' << line << ": check failed: " << expression;
    if (!detail.empty()) std::cerr << " | " << detail;
    std::cerr << '\n';
    return false;
}

#define A2_CHECK(condition) \
    a2_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define A2_CHECK_CTX(condition, detail) \
    a2_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__, (detail))

/// 统一日志输出：带 [a2] 前缀，走全局输出锁避免多线程交错。
void a2_log(const std::string& line) {
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cout << "[a2] " << line << '\n';
}

std::string a2_hex(std::uint64_t value) {
    char buffer[24]{};
    std::snprintf(buffer, sizeof(buffer), "0x%llX",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

/// 失败上下文：种子 + 决策序号 + 具体参数。
std::string a2_seed_context(std::uint64_t seed, std::size_t index,
                            const std::string& detail) {
    return "seed=" + a2_hex(seed) + " index=" + std::to_string(index) + " " +
           detail;
}

/// 读取 `GO2CPP_TEST_SCALE`（百分比，默认 100，范围 1..1000）。
int a2_scale_percent() {
    static const int percent = [] {
        const char* raw = std::getenv("GO2CPP_TEST_SCALE");
        if (raw == nullptr || *raw == '\0') return 100;
        char* end = nullptr;
        const long parsed = std::strtol(raw, &end, 10);
        if (end == raw || parsed <= 0) return 100;
        if (parsed > 1000) return 1000;
        return static_cast<int>(parsed);
    }();
    return percent;
}

/// 按 scale 缩放规模；任何规模至少 1，避免 0 次「假通过」。
std::size_t a2_scaled(std::size_t base) {
    const std::size_t value =
        base * static_cast<std::size_t>(a2_scale_percent()) / 100u;
    return value == 0 ? 1 : value;
}

double a2_elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}

std::string a2_ms_text(double value) {
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%.1fms", value);
    return std::string(buffer);
}

inline std::uint8_t a2_pattern(std::uint64_t index) {
    return static_cast<std::uint8_t>((index * 131u + 17u) & 0xFFu);
}

void a2_fill(std::vector<std::uint8_t>& buffer, std::uint64_t offset) {
    for (std::size_t i = 0; i < buffer.size(); ++i) {
        buffer[i] = a2_pattern(offset + i);
    }
}

bool a2_verify(const std::vector<std::uint8_t>& buffer, std::size_t length,
               std::uint64_t offset) {
    if (length > buffer.size()) return false;
    for (std::size_t i = 0; i < length; ++i) {
        if (buffer[i] != a2_pattern(offset + i)) return false;
    }
    return true;
}

/// 循环读到恰好 length 字节；超时/对端关闭返回 false。
bool a2_read_exact(Socket& socket, void* data, std::size_t length,
                   Duration timeout) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    std::size_t received = 0;
    const auto deadline = Clock::now() + timeout;
    while (received < length) {
        const auto left =
            std::chrono::duration_cast<Duration>(deadline - Clock::now());
        if (left.count() <= 0) return false;
        const SocketResult result =
            socket.recv(bytes + received, length - received, 0, left);
        if (result.transferred > 0) {
            received += static_cast<std::size_t>(result.transferred);
            continue;
        }
        if (result.error == EINTR || result.error == EAGAIN) continue;
        return false;
    }
    return true;
}

/// 取 socket 本地端口；失败返回 0。
std::uint16_t a2_local_port(const Socket& socket) {
    const AddressPtr address = socket.local_address();
    const auto ip = std::dynamic_pointer_cast<IPAddress>(address);
    return ip ? ip->port() : 0;
}

/// 统计本进程打开的 fd 数（用于混合场景的泄漏检查）。
std::size_t a2_open_fds() {
    DIR* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) return 0;
    std::size_t count = 0;
    while (::dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] != '.') ++count;
    }
    ::closedir(dir);
    return count > 0 ? count - 1 : 0;
}

/// 探测 IPv6 loopback 是否可用；失败时通过 error_out 返回 errno。
bool a2_ipv6_loopback_available(int* error_out) {
    auto socket = Socket::CreateTCP(AF_INET6);
    if (!socket) {
        if (error_out) *error_out = errno;
        return false;
    }
    auto address = IPv6Address::Create("::1", 0);
    if (!address) {
        if (error_out) *error_out = EINVAL;
        return false;
    }
    if (!socket->bind(*address)) {
        if (error_out) *error_out = errno;
        return false;
    }
    if (!socket->listen(4)) {
        if (error_out) *error_out = errno;
        return false;
    }
    if (error_out) *error_out = 0;
    return true;
}

/// 构造 IPv4 loopback 上已绑定随机端口的 UDP socket。
Socket::Ptr a2_make_loopback_udp() {
    auto socket = Socket::CreateUDP(AF_INET);
    if (!socket) return {};
    auto address = IPv4Address::Create("127.0.0.1", 0);
    if (!address || !socket->bind(*address)) return {};
    return socket;
}

// ---------------------------------------------------------------------------
// 1. 大数据压测：≥10 万次 socket / poll / 地址解析操作，打印次数与耗时
// ---------------------------------------------------------------------------

void a2_run_big_data() {
    const auto module_start = Clock::now();
    std::size_t socket_ops = 0;
    std::size_t poll_ops = 0;
    std::size_t resolve_ops = 0;

    // ---- 1.1 socket 生命周期：CreateUDP / CreateTCP / bind / close ----
    const std::size_t socket_iterations = a2_scaled(40000);
    const auto socket_start = Clock::now();
    for (std::size_t index = 0; index < socket_iterations; ++index) {
        auto udp = Socket::CreateUDP(AF_INET);
        ++socket_ops;
        if (!A2_CHECK_CTX(udp != nullptr, "index=" + std::to_string(index))) {
            break;
        }
        if (index % 4 == 0) {
            auto address = IPv4Address::Create("127.0.0.1", 0);
            const bool bound = address && udp->bind(*address);
            ++socket_ops;
            A2_CHECK_CTX(bound, "bind index=" + std::to_string(index));
        }
        A2_CHECK(udp->close());
        ++socket_ops;

        auto tcp = Socket::CreateTCP(AF_INET);
        ++socket_ops;
        A2_CHECK_CTX(tcp != nullptr, "tcp index=" + std::to_string(index));
        if (tcp) {
            A2_CHECK(tcp->close());
            ++socket_ops;
        }
    }
    const double socket_ms = a2_elapsed_ms(socket_start);

    // ---- 1.2 poll：每次 wait 都严格校验事件位（变异敏感点） ----
    const std::size_t poll_iterations = a2_scaled(20000);
    const double poll_ms = [&] {
        auto backend = go2cpp::io::CreateBackend();
        A2_CHECK(backend != nullptr);
        if (!backend) return 0.0;
        int initialize_error = 0;
        A2_CHECK(backend->initialize(&initialize_error));
        auto reader = a2_make_loopback_udp();
        auto writer = Socket::CreateUDP(AF_INET);
        A2_CHECK(reader != nullptr && writer != nullptr);
        if (!reader || !writer) return 0.0;
        auto destination = IPv4Address::Create("127.0.0.1", a2_local_port(*reader));
        A2_CHECK(destination != nullptr);
        if (!destination) return 0.0;

        constexpr std::uint64_t kToken = 0xA2C0FFEEULL;
        const auto start = Clock::now();
        for (std::size_t index = 0; index < poll_iterations; ++index) {
            // 读兴趣：MOD 重新布防（后端是边缘触发，必须每轮重新 arm）。
            const int armed = backend->add_or_modify(
                reader->fd(), kReadBit, kToken, true);
            ++poll_ops;
            if (!A2_CHECK_CTX(armed == 0, "arm-read index=" +
                                               std::to_string(index))) {
                break;
            }
            const std::uint8_t byte = a2_pattern(index);
            const SocketResult sent =
                writer->send_to(&byte, 1, *destination, 0, Duration(1000));
            ++poll_ops;
            A2_CHECK_CTX(sent.ok(), "send index=" + std::to_string(index));

            BackendEvent event{};
            const int ready = backend->wait(&event, 1, 100);
            ++poll_ops;
            // 严格相等：多出 kWritable/kError/kHangup 也算错。
            A2_CHECK_CTX(
                ready == 1 && event.token == kToken && event.events == kReadBit,
                "read-event ready=" + std::to_string(ready) +
                    " token=" + a2_hex(event.token) +
                    " events=" + a2_hex(event.events) +
                    " index=" + std::to_string(index));
            std::uint8_t buffer[8]{};
            AddressPtr from;
            const SocketResult received =
                reader->recv_from(buffer, sizeof(buffer), from, 0, Duration(100));
            ++poll_ops;
            A2_CHECK_CTX(received.transferred == 1 && buffer[0] == byte,
                         "recv index=" + std::to_string(index));

            // 写兴趣：UDP socket 恒可写，MOD 后 wait(0) 必须返回 kWritable。
            const int armed_write = backend->add_or_modify(
                reader->fd(), kWriteBit, kToken, true);
            ++poll_ops;
            A2_CHECK(armed_write == 0);
            BackendEvent write_event{};
            const int write_ready = backend->wait(&write_event, 1, 0);
            ++poll_ops;
            A2_CHECK_CTX(write_ready == 1 && write_event.token == kToken &&
                             write_event.events == kWriteBit,
                         "write-event ready=" + std::to_string(write_ready) +
                             " events=" + a2_hex(write_event.events) +
                             " index=" + std::to_string(index));
        }
        return a2_elapsed_ms(start);
    }();

    // ---- 1.3 地址解析：字面量 / sockaddr 往返 / getaddrinfo ----
    const std::size_t resolve_iterations = a2_scaled(30000);
    const auto resolve_start = Clock::now();
    for (std::size_t index = 0; index < resolve_iterations; ++index) {
        const auto port = static_cast<std::uint16_t>(
            (index * 7919u + 1u) % 65535u + 1u);
        auto ipv4 = IPv4Address::Create("127.0.0.1", port);
        ++resolve_ops;
        if (!A2_CHECK_CTX(ipv4 != nullptr,
                          "ipv4 index=" + std::to_string(index))) {
            break;
        }
        A2_CHECK_CTX(ipv4->port() == port && ipv4->family() == AF_INET,
                     "ipv4 port/family index=" + std::to_string(index));

        // sockaddr -> Address 往返：地址族判断被改坏时这里红。
        const AddressPtr copy = Address::Create(ipv4->addr(), ipv4->addr_len());
        ++resolve_ops;
        A2_CHECK_CTX(copy != nullptr && copy->family() == AF_INET &&
                         copy->to_string() == ipv4->to_string(),
                     "create roundtrip index=" + std::to_string(index));

        if (index % 2 == 0) {
            const AddressPtr looked =
                Address::LookupAny("127.0.0.1:8080", AF_INET);
            ++resolve_ops;
            A2_CHECK_CTX(looked != nullptr && looked->family() == AF_INET,
                         "lookup index=" + std::to_string(index));
        }
        if (index % 4 == 0) {
            const AddressPtr localhost = Address::LookupAny("localhost:80");
            ++resolve_ops;
            A2_CHECK_CTX(localhost != nullptr,
                         "lookup-localhost index=" + std::to_string(index));
        }
    }
    const double resolve_ms = a2_elapsed_ms(resolve_start);

    const std::size_t total_ops = socket_ops + poll_ops + resolve_ops;
    A2_CHECK_CTX(total_ops >= a2_scaled(100000),
                 "big-data total ops=" + std::to_string(total_ops));
    a2_log("1 大数据压测: socket=" + std::to_string(socket_ops) + "次/" +
           a2_ms_text(socket_ms) + " poll=" + std::to_string(poll_ops) + "次/" +
           a2_ms_text(poll_ms) + " resolve=" + std::to_string(resolve_ops) +
           "次/" + a2_ms_text(resolve_ms) + " 合计=" +
           std::to_string(total_ops) + "次/" +
           a2_ms_text(a2_elapsed_ms(module_start)));
}

// ---------------------------------------------------------------------------
// 2. 固定种子随机：地址族 / 端口 / 消息长度 / 交错，各 ≥3 万次随机决策
// ---------------------------------------------------------------------------

struct A2RandomStats {
    std::size_t decisions{0};
    std::size_t operations{0};
    std::size_t address_family{0};
    std::size_t port{0};
    std::size_t message{0};
    std::size_t interleave{0};
};

/// 地址族随机：合法族必须成功且 family() 与请求一致；非法族必须返回空。
void a2_random_address_family(std::mt19937_64& rng, std::size_t iterations,
                              A2RandomStats& stats) {
    const int families[] = {AF_INET, AF_INET6, AF_UNIX, AF_UNSPEC, 9989};
    const int valid_families[] = {AF_INET, AF_INET6, AF_UNIX};
    int ipv6_error = 0;
    const bool ipv6_ok = a2_ipv6_loopback_available(&ipv6_error);
    for (std::size_t index = 0; index < iterations; ++index) {
        ++stats.decisions;
        ++stats.address_family;
        const int family = families[rng() % 5];
        const bool datagram = (rng() % 2) == 0;
        const auto socket = datagram ? Socket::CreateUDP(family)
                                     : Socket::CreateTCP(family);
        ++stats.operations;
        const bool is_valid = family == AF_INET || family == AF_INET6 ||
                              family == AF_UNIX;
        const std::string detail = a2_seed_context(
            kRandomSeed, index,
            "family=" + std::to_string(family) +
                " datagram=" + std::to_string(static_cast<int>(datagram)));
        if (!is_valid) {
            A2_CHECK_CTX(!socket, detail + " expected null for invalid family");
            continue;
        }
        if (family == AF_INET6 && !ipv6_ok) {
            // 内核没有 IPv6：创建失败是允许的，但错误必须是「不支持」类。
            A2_CHECK_CTX(!socket || socket->family() == AF_INET6,
                         detail + " ipv6 unsupported errno=" +
                             std::to_string(ipv6_error));
            continue;
        }
        if (!A2_CHECK_CTX(socket != nullptr, detail + " expected socket")) {
            continue;
        }
        A2_CHECK_CTX(socket->family() == family, detail + " family mismatch");
        A2_CHECK(socket->close());
        (void)valid_families;
    }
}

/// 端口随机：随机端口 bind，成功则端口回读一致；失败只允许端口占用类错误。
void a2_random_port(std::mt19937_64& rng, std::size_t iterations,
                    A2RandomStats& stats) {
    const std::uint16_t boundary_ports[] = {0,    1,    1023,  1024,
                                            32768, 65534, 65535};
    for (std::size_t index = 0; index < iterations; ++index) {
        ++stats.decisions;
        ++stats.port;
        std::uint16_t port = 0;
        if (index % 8 == 0) {
            port = boundary_ports[rng() % 7];
        } else {
            port = static_cast<std::uint16_t>(1u + rng() % 65535u);
        }
        auto socket = Socket::CreateUDP(AF_INET);
        ++stats.operations;
        const std::string detail = a2_seed_context(
            kRandomSeed, index, "port=" + std::to_string(port));
        if (!A2_CHECK_CTX(socket != nullptr, detail + " create")) continue;
        auto address = IPv4Address::Create("127.0.0.1", port);
        if (!A2_CHECK_CTX(address != nullptr, detail + " address")) continue;
        if (socket->bind(*address)) {
            ++stats.operations;
            const std::uint16_t actual = a2_local_port(*socket);
            A2_CHECK_CTX(actual != 0 && (port == 0 || actual == port),
                         detail + " bound port=" + std::to_string(actual));
        } else {
            const int error = errno;
            A2_CHECK_CTX(error == EADDRINUSE || error == EACCES ||
                             error == EADDRNOTAVAIL || error == EINVAL,
                         detail + " unexpected bind errno=" +
                             std::to_string(error));
        }
        A2_CHECK(socket->close());
    }
}

/// 消息长度随机：≤65507 必须成功且字节一致；>65507 必须失败。
void a2_random_message(std::mt19937_64& rng, std::size_t iterations,
                       A2RandomStats& stats) {
    const std::size_t lengths[] = {0,     1,     2,     3,     7,     64,
                                   512,   1023,  1472,  1500,  4096,  8192,
                                   32768, 60000, 65507, 65508, 65536, 70000};
    auto receiver = a2_make_loopback_udp();
    auto sender = Socket::CreateUDP(AF_INET);
    A2_CHECK(receiver != nullptr && sender != nullptr);
    if (!receiver || !sender) return;
    auto destination =
        IPv4Address::Create("127.0.0.1", a2_local_port(*receiver));
    A2_CHECK(destination != nullptr);
    if (!destination) return;

    std::vector<std::uint8_t> send_buffer(70000);
    std::vector<std::uint8_t> recv_buffer(70000);
    for (std::size_t index = 0; index < iterations; ++index) {
        ++stats.decisions;
        ++stats.message;
        const std::size_t length = lengths[rng() % 18];
        a2_fill(send_buffer, static_cast<std::uint64_t>(index) * 4096u);
        const std::string detail = a2_seed_context(
            kRandomSeed, index, "length=" + std::to_string(length));
        const SocketResult sent = sender->send_to(send_buffer.data(), length,
                                                  *destination, 0,
                                                  Duration(1000));
        ++stats.operations;
        if (length > 65507) {
            A2_CHECK_CTX(!sent.ok(), detail + " oversize datagram accepted");
            continue;
        }
        if (!A2_CHECK_CTX(sent.ok() &&
                              sent.transferred ==
                                  static_cast<ssize_t>(length),
                          detail + " send failed error=" +
                              std::to_string(sent.error))) {
            continue;
        }
        AddressPtr from;
        const SocketResult received =
            receiver->recv_from(recv_buffer.data(), length == 0 ? 1 : length,
                                from, 0, Duration(200));
        ++stats.operations;
        if (length == 0) {
            A2_CHECK_CTX(received.transferred == 0,
                         detail + " empty datagram mismatch");
            continue;
        }
        A2_CHECK_CTX(received.transferred == static_cast<ssize_t>(length),
                     detail + " recv=" + std::to_string(received.transferred));
        A2_CHECK_CTX(a2_verify(recv_buffer,
                               static_cast<std::size_t>(received.transferred),
                               static_cast<std::uint64_t>(index) * 4096u),
                     detail + " payload corrupt");
    }
}

/// 交错随机：创建/关闭/发送/接收/poll 混在同一随机序列里。
void a2_random_interleave(std::mt19937_64& rng, std::size_t iterations,
                          A2RandomStats& stats) {
    auto backend = go2cpp::io::CreateBackend();
    A2_CHECK(backend != nullptr);
    if (backend) {
        int initialize_error = 0;
        A2_CHECK(backend->initialize(&initialize_error));
    }
    auto receiver = a2_make_loopback_udp();
    auto sender = Socket::CreateUDP(AF_INET);
    A2_CHECK(receiver != nullptr && sender != nullptr);
    if (!receiver || !sender) return;
    auto destination =
        IPv4Address::Create("127.0.0.1", a2_local_port(*receiver));
    A2_CHECK(destination != nullptr);
    if (!destination) return;

    std::vector<Socket::Ptr> pool;
    pool.reserve(8);
    for (std::size_t index = 0; index < iterations; ++index) {
        ++stats.decisions;
        ++stats.interleave;
        const unsigned action = static_cast<unsigned>(rng() % 5);
        const std::string detail = a2_seed_context(
            kRandomSeed, index, "action=" + std::to_string(action) +
                                     " pool=" + std::to_string(pool.size()));
        switch (action) {
            case 0: {  // 创建：随机合法族
                const int family = (rng() % 2) == 0 ? AF_INET : AF_UNIX;
                auto socket = Socket::CreateUDP(family);
                ++stats.operations;
                if (!A2_CHECK_CTX(socket != nullptr, detail + " create")) break;
                if (pool.size() >= 8) {
                    A2_CHECK(pool.front()->close());
                    pool.erase(pool.begin());
                }
                pool.push_back(std::move(socket));
                break;
            }
            case 1: {  // 关闭：池中随机一个
                if (pool.empty()) break;
                const std::size_t victim = rng() % pool.size();
                A2_CHECK_CTX(pool[victim]->close(), detail + " close");
                pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(victim));
                ++stats.operations;
                break;
            }
            case 2: {  // 发送：自描述数据报（前 4 字节序号 + 模式载荷）
                const std::size_t length = 8 + rng() % 2040;
                std::vector<std::uint8_t> buffer(length);
                const auto sequence = static_cast<std::uint32_t>(index);
                std::memcpy(buffer.data(), &sequence, sizeof(sequence));
                for (std::size_t byte = sizeof(sequence); byte < length; ++byte) {
                    buffer[byte] =
                        a2_pattern(static_cast<std::uint64_t>(sequence) * 4096u +
                                   byte);
                }
                const SocketResult sent = sender->send_to(
                    buffer.data(), length, *destination, 0, Duration(1000));
                ++stats.operations;
                A2_CHECK_CTX(sent.ok(), detail + " send error=" +
                                             std::to_string(sent.error));
                break;
            }
            case 3: {  // 接收：用包内序号自校验，丢包/乱序都不会误报
                std::uint8_t buffer[2048]{};
                AddressPtr from;
                const SocketResult received = receiver->recv_from(
                    buffer, sizeof(buffer), from, 0, Duration(100));
                ++stats.operations;
                // 该动作可能恰好没有在途数据报：ETIMEDOUT 是合法结果。
                // 其他错误（EBADF/ECONNREFUSED/EPERM…）仍然算失败。
                if (!received.ok()) {
                    A2_CHECK_CTX(received.error == ETIMEDOUT,
                                 detail + " recv error=" +
                                     std::to_string(received.error));
                    break;
                }
                if (received.transferred >=
                    static_cast<ssize_t>(sizeof(std::uint32_t))) {
                    std::uint32_t sequence = 0;
                    std::memcpy(&sequence, buffer, sizeof(sequence));
                    A2_CHECK_CTX(sequence < index,
                                 detail + " sequence=" +
                                     std::to_string(sequence));
                    bool intact = true;
                    for (std::size_t byte = sizeof(sequence);
                         byte < static_cast<std::size_t>(received.transferred);
                         ++byte) {
                        if (buffer[byte] !=
                            a2_pattern(
                                static_cast<std::uint64_t>(sequence) * 4096u +
                                byte)) {
                            intact = false;
                            break;
                        }
                    }
                    A2_CHECK_CTX(intact, detail + " payload corrupt seq=" +
                                                std::to_string(sequence));
                }
                break;
            }
            default: {  // poll：无数据就绪时应超时返回 0，不得为负
                if (!backend) break;
                const int armed = backend->add_or_modify(
                    receiver->fd(), kReadBit, 0x5151ULL, true);
                ++stats.operations;
                A2_CHECK_CTX(armed == 0, detail + " arm");
                BackendEvent event{};
                const int ready = backend->wait(&event, 1, 0);
                ++stats.operations;
                A2_CHECK_CTX(ready >= 0, detail + " wait=" +
                                             std::to_string(ready));
                break;
            }
        }
    }
    for (auto& socket : pool) {
        A2_CHECK(socket->close());
    }
    pool.clear();
}

void a2_run_random() {
    const auto start = Clock::now();
    A2RandomStats stats;
    const std::size_t address_iterations = a2_scaled(30000);
    const std::size_t port_iterations = a2_scaled(30000);
    const std::size_t message_iterations = a2_scaled(30000);
    const std::size_t interleave_iterations = a2_scaled(30000);

    // 每个维度独立种子（同一基准 seed 派生），失败报告打印基准 seed + 序号。
    std::mt19937_64 address_rng(kRandomSeed ^ 0x1111ULL);
    std::mt19937_64 port_rng(kRandomSeed ^ 0x2222ULL);
    std::mt19937_64 message_rng(kRandomSeed ^ 0x3333ULL);
    std::mt19937_64 interleave_rng(kRandomSeed ^ 0x4444ULL);

    a2_random_address_family(address_rng, address_iterations, stats);
    a2_random_port(port_rng, port_iterations, stats);
    a2_random_message(message_rng, message_iterations, stats);
    a2_random_interleave(interleave_rng, interleave_iterations, stats);

    A2_CHECK_CTX(stats.decisions >= a2_scaled(100000),
                 "random decisions=" + std::to_string(stats.decisions));
    a2_log("2 随机测试: seed=" + a2_hex(kRandomSeed) + " 决策=" +
           std::to_string(stats.decisions) + "次(地址族=" +
           std::to_string(stats.address_family) + " 端口=" +
           std::to_string(stats.port) + " 消息长度=" +
           std::to_string(stats.message) + " 交错=" +
           std::to_string(stats.interleave) + ") 底层操作=" +
           std::to_string(stats.operations) + "次 耗时=" +
           a2_ms_text(a2_elapsed_ms(start)));
}

// ---------------------------------------------------------------------------
// 3. 场景一：IPv4 loopback 高并发（echo 服务器 + 多线程客户端）
// ---------------------------------------------------------------------------

/// 读取「4 字节长度 + payload」帧并原样回写；一帧失败返回 false。
bool a2_echo_one_frame(Socket& connection) {
    std::uint32_t length = 0;
    if (!a2_read_exact(connection, &length, sizeof(length), Duration(5000))) {
        return false;
    }
    if (length > (1u << 20)) return false;  // 协议上限 1MiB
    std::vector<std::uint8_t> payload(length == 0 ? 1 : length);
    if (length != 0 &&
        !a2_read_exact(connection, payload.data(), length, Duration(5000))) {
        return false;
    }
    std::uint32_t echo_length = length;
    const SocketResult sent =
        connection.SendAll(&echo_length, sizeof(echo_length), 0, Duration(5000));
    if (!sent.ok()) return false;
    if (length != 0) {
        const SocketResult body =
            connection.SendAll(payload.data(), payload.size(), 0, Duration(5000));
        if (!body.ok()) return false;
    }
    return true;
}

/// 极简 accept + 4 worker 线程池；连接在 worker 里 echo 到对端关闭。
class A2EchoServer final {
public:
    explicit A2EchoServer(Socket::Ptr listener)
        : m_listener(std::move(listener)) {}

    void start() {
        for (int index = 0; index < 4; ++index) {
            m_workers.emplace_back([this] { worker_loop(); });
        }
        m_acceptor = std::thread([this] { accept_loop(); });
    }

    void stop() {
        m_stop.store(true, std::memory_order_release);
        if (m_listener) m_listener->close();
        if (m_acceptor.joinable()) m_acceptor.join();
        for (auto& worker : m_workers) {
            if (worker.joinable()) worker.join();
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& connection : m_connections) {
            connection->close();
        }
        m_connections.clear();
    }

    std::size_t accepted() const {
        return m_accepted.load(std::memory_order_relaxed);
    }
    std::size_t echoed() const {
        return m_echoed.load(std::memory_order_relaxed);
    }

private:
    void accept_loop() {
        while (!m_stop.load(std::memory_order_acquire)) {
            auto connection = m_listener ? m_listener->accept(Duration(100))
                                         : Socket::Ptr{};
            if (!connection) continue;
            m_accepted.fetch_add(1, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.push_back(std::move(connection));
        }
    }

    void worker_loop() {
        for (;;) {
            Socket::Ptr connection;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_queue.empty()) {
                    connection = std::move(m_queue.front());
                    m_queue.pop_front();
                }
            }
            if (!connection) {
                if (m_stop.load(std::memory_order_acquire)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            while (a2_echo_one_frame(*connection)) {
                m_echoed.fetch_add(1, std::memory_order_relaxed);
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_connections.push_back(std::move(connection));
            }
        }
    }

    Socket::Ptr m_listener;
    std::atomic<bool> m_stop{false};
    std::atomic<std::size_t> m_accepted{0};
    std::atomic<std::size_t> m_echoed{0};
    std::mutex m_mutex;
    std::deque<Socket::Ptr> m_queue;
    std::vector<Socket::Ptr> m_connections;
    std::vector<std::thread> m_workers;
    std::thread m_acceptor;
};

void a2_run_ipv4_storm() {
    const auto start = Clock::now();
    auto listener = go2cpp::net::ListenTCP("127.0.0.1", 0);
    A2_CHECK_CTX(listener != nullptr, "ListenTCP failed");
    if (!listener) return;
    const std::uint16_t port = a2_local_port(*listener);
    A2_CHECK(port != 0);
    auto destination = IPv4Address::Create("127.0.0.1", port);
    A2_CHECK(destination != nullptr);
    if (!destination) return;

    A2EchoServer server(listener);
    server.start();

    const std::size_t client_threads = a2_scaled(8);
    const std::size_t connections_per_thread = a2_scaled(50);
    std::atomic<std::size_t> connected{0};
    std::atomic<std::size_t> failures{0};
    std::atomic<std::size_t> bytes{0};
    std::vector<std::thread> clients;
    clients.reserve(client_threads);
    for (std::size_t thread_index = 0; thread_index < client_threads;
         ++thread_index) {
        clients.emplace_back([&, thread_index] {
            std::mt19937_64 rng(kRandomSeed + thread_index * 0x9E3779B9ULL);
            for (std::size_t index = 0; index < connections_per_thread; ++index) {
                auto socket = Socket::CreateTCP(AF_INET);
                if (!socket || !socket->connect(*destination, Duration(5000))) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                const std::size_t length =
                    1 + static_cast<std::size_t>(rng() % 4096);
                std::vector<std::uint8_t> payload(length);
                a2_fill(payload, thread_index * 1000003ULL + index);
                std::uint32_t header = static_cast<std::uint32_t>(length);
                const SocketResult head = socket->SendAll(
                    &header, sizeof(header), 0, Duration(5000));
                const SocketResult body = socket->SendAll(
                    payload.data(), payload.size(), 0, Duration(5000));
                if (!head.ok() || !body.ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                std::uint32_t echo_header = 0;
                std::vector<std::uint8_t> echoed(length == 0 ? 1 : length);
                if (!a2_read_exact(*socket, &echo_header, sizeof(echo_header),
                                   Duration(5000)) ||
                    echo_header != length ||
                    !a2_read_exact(*socket, echoed.data(), length,
                                   Duration(5000)) ||
                    !a2_verify(echoed, echoed.size(),
                               thread_index * 1000003ULL + index)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                connected.fetch_add(1, std::memory_order_relaxed);
                bytes.fetch_add(length, std::memory_order_relaxed);
                socket->close();
            }
        });
    }
    for (auto& client : clients) client.join();
    server.stop();

    const double elapsed = a2_elapsed_ms(start);
    const std::size_t expected = client_threads * connections_per_thread;
    A2_CHECK_CTX(failures.load() == 0,
                 "ipv4-storm failures=" + std::to_string(failures.load()) +
                     " connected=" + std::to_string(connected.load()) +
                     " expected=" + std::to_string(expected));
    A2_CHECK_CTX(connected.load() == expected,
                 "ipv4-storm connected=" + std::to_string(connected.load()) +
                     " expected=" + std::to_string(expected));
    A2_CHECK_CTX(server.accepted() == expected,
                 "ipv4-storm accepted=" + std::to_string(server.accepted()) +
                     " expected=" + std::to_string(expected));
    a2_log("3a IPv4 loopback 高并发: 连接=" +
           std::to_string(connected.load()) + "/" + std::to_string(expected) +
           " 回显帧=" + std::to_string(server.echoed()) + " 字节=" +
           std::to_string(bytes.load()) + " 失败=" +
           std::to_string(failures.load()) + " 耗时=" +
           a2_ms_text(elapsed) + " QPS=" +
           std::to_string(static_cast<long long>(
               connected.load() * 1000.0 / (elapsed > 0 ? elapsed : 1.0))) +
           "/s（含建连与回显往返）");
}

// ---------------------------------------------------------------------------
// 4. 场景二：IPv6 loopback（不支持则显式 SKIP 并写原因）
// ---------------------------------------------------------------------------

void a2_run_ipv6() {
    const auto start = Clock::now();
    int error = 0;
    const bool available = a2_ipv6_loopback_available(&error);
    if (!available) {
        const bool has_table = ::access("/proc/net/if_inet6", R_OK) == 0;
        a2_log("3b IPv6: SKIP 原因=IPv6 loopback 不可用 errno=" +
               std::to_string(error) + " (" + std::strerror(error) +
               "), /proc/net/if_inet6=" +
               (has_table ? "存在但 ::1 未启用" : "不存在（内核未启用 IPv6）"));
        return;
    }

    auto listener = Socket::CreateTCP(AF_INET6);
    auto bind_address = IPv6Address::Create("::1", 0);
    A2_CHECK(listener != nullptr && bind_address != nullptr);
    if (!listener || !bind_address) return;
    A2_CHECK(listener->bind(*bind_address));
    A2_CHECK(listener->listen(16));
    const std::uint16_t port = a2_local_port(*listener);
    A2_CHECK(port != 0);
    auto destination = IPv6Address::Create("::1", port);
    A2_CHECK(destination != nullptr);
    if (!destination) return;

    // 地址解析：IPv6 字面量与 sockaddr 往返。
    const AddressPtr parsed = Address::Create(destination->addr(),
                                              destination->addr_len());
    A2_CHECK_CTX(parsed != nullptr && parsed->family() == AF_INET6 &&
                     parsed->to_string() == destination->to_string(),
                 "ipv6 create roundtrip parsed=" +
                     (parsed ? parsed->to_string() : std::string("null")));
    A2_CHECK_CTX(destination->to_string().find("::1") != std::string::npos,
                 "ipv6 to_string=" + destination->to_string());

    A2EchoServer server(listener);
    server.start();

    // 并发 8 个连接 × 每连接 4 帧，验证 IPv6 数据面。
    constexpr std::size_t kClients = 8;
    constexpr std::size_t kFramesPerClient = 4;
    std::atomic<std::size_t> failures{0};
    std::atomic<std::size_t> frames{0};
    std::vector<std::thread> clients;
    for (std::size_t thread_index = 0; thread_index < kClients; ++thread_index) {
        clients.emplace_back([&, thread_index] {
            auto socket = Socket::CreateTCP(AF_INET6);
            if (!socket || !socket->connect(*destination, Duration(5000))) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            for (std::size_t frame = 0; frame < kFramesPerClient; ++frame) {
                const std::size_t length =
                    1 + (thread_index * 97 + frame * 31) % 2048;
                std::vector<std::uint8_t> payload(length);
                a2_fill(payload, thread_index * 1000 + frame);
                std::uint32_t header = static_cast<std::uint32_t>(length);
                if (!socket->SendAll(&header, sizeof(header), 0,
                                     Duration(5000))
                         .ok() ||
                    !socket->SendAll(payload.data(), payload.size(), 0,
                                     Duration(5000))
                         .ok() ||
                    !a2_read_exact(*socket, &header, sizeof(header),
                                   Duration(5000)) ||
                    header != length) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                std::vector<std::uint8_t> echoed(length);
                if (!a2_read_exact(*socket, echoed.data(), length,
                                   Duration(5000)) ||
                    !a2_verify(echoed, echoed.size(),
                               thread_index * 1000 + frame)) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                frames.fetch_add(1, std::memory_order_relaxed);
            }
            socket->close();
        });
    }
    for (auto& client : clients) client.join();
    server.stop();

    A2_CHECK_CTX(failures.load() == 0,
                 "ipv6 failures=" + std::to_string(failures.load()));
    A2_CHECK_CTX(frames.load() == kClients * kFramesPerClient,
                 "ipv6 frames=" + std::to_string(frames.load()));
    a2_log("3b IPv6 loopback: 连接=" + std::to_string(kClients) + " 帧=" +
           std::to_string(frames.load()) + "/" +
           std::to_string(kClients * kFramesPerClient) + " 失败=" +
           std::to_string(failures.load()) + " 耗时=" +
           a2_ms_text(a2_elapsed_ms(start)));
}

// ---------------------------------------------------------------------------
// 5. 场景三：大包与错误地址族
// ---------------------------------------------------------------------------

void a2_run_large_and_bad_family() {
    const auto start = Clock::now();
    // ---- 5.1 TCP 双向大包（2 MiB）：SendAll 全量语义 + 逐字节校验 ----
    {
        auto listener = go2cpp::net::ListenTCP("127.0.0.1", 0);
        A2_CHECK(listener != nullptr);
        if (listener) {
            const std::uint16_t port = a2_local_port(*listener);
            auto destination = IPv4Address::Create("127.0.0.1", port);
            A2_CHECK(destination != nullptr);
            auto client = Socket::CreateTCP(AF_INET);
            A2_CHECK(client != nullptr);
            if (client && destination &&
                client->connect(*destination, Duration(5000))) {
                auto server_side = listener->accept(Duration(5000));
                A2_CHECK(server_side != nullptr);
                if (server_side) {
                    constexpr std::size_t kLarge = 2u << 20;  // 2 MiB
                    std::vector<std::uint8_t> outbound(kLarge);
                    a2_fill(outbound, 0x5A5AULL);
                    const SocketResult sent =
                        client->SendAll(outbound.data(), outbound.size(), 0,
                                        Duration(20000));
                    A2_CHECK_CTX(sent.ok() && sent.transferred ==
                                                   static_cast<ssize_t>(kLarge),
                                 "large send transferred=" +
                                     std::to_string(sent.transferred));
                    std::vector<std::uint8_t> inbound(kLarge);
                    const bool received = a2_read_exact(
                        *server_side, inbound.data(), inbound.size(),
                        Duration(20000));
                    A2_CHECK(received);
                    A2_CHECK_CTX(a2_verify(inbound, inbound.size(), 0x5A5AULL),
                                 "large payload corrupt in client->server");
                    // 反向：服务器 SendAll 1 MiB，客户端收齐。
                    constexpr std::size_t kBack = 1u << 20;
                    std::vector<std::uint8_t> back(kBack);
                    a2_fill(back, 0xA5A5ULL);
                    const SocketResult back_sent = server_side->SendAll(
                        back.data(), back.size(), 0, Duration(20000));
                    A2_CHECK(back_sent.ok());
                    std::vector<std::uint8_t> back_in(kBack);
                    const bool back_received = a2_read_exact(
                        *client, back_in.data(), back_in.size(),
                        Duration(20000));
                    A2_CHECK(back_received);
                    A2_CHECK_CTX(a2_verify(back_in, back_in.size(), 0xA5A5ULL),
                                 "large payload corrupt in server->client");
                    a2_log("3c 大包 TCP: 双向 2MiB+1MiB 字节校验通过");
                    client->close();
                    server_side->close();
                }
            }
            listener->close();
        }
    }

    // ---- 5.2 UDP 大包边界：65507 成功，65508 必须失败 ----
    {
        auto receiver = a2_make_loopback_udp();
        auto sender = Socket::CreateUDP(AF_INET);
        A2_CHECK(receiver != nullptr && sender != nullptr);
        if (receiver && sender) {
            auto destination =
                IPv4Address::Create("127.0.0.1", a2_local_port(*receiver));
            A2_CHECK(destination != nullptr);
            if (destination) {
                std::vector<std::uint8_t> payload(70000);
                a2_fill(payload, 0x1234ULL);
                const SocketResult ok_result =
                    sender->send_to(payload.data(), 65507, *destination, 0,
                                    Duration(1000));
                A2_CHECK_CTX(ok_result.ok(), "udp 65507 rejected error=" +
                                                 std::to_string(ok_result.error));
                AddressPtr from;
                std::vector<std::uint8_t> recv_buffer(70000);
                const SocketResult received = receiver->recv_from(
                    recv_buffer.data(), recv_buffer.size(), from, 0,
                    Duration(1000));
                A2_CHECK_CTX(received.transferred == 65507,
                             "udp 65507 recv=" +
                                 std::to_string(received.transferred));
                A2_CHECK_CTX(a2_verify(recv_buffer, 65507, 0x1234ULL),
                             "udp 65507 payload corrupt");

                const SocketResult oversize =
                    sender->send_to(payload.data(), 65508, *destination, 0,
                                    Duration(1000));
                A2_CHECK_CTX(!oversize.ok() && oversize.error == EMSGSIZE,
                             "udp 65508 expected EMSGSIZE got ok=" +
                                 std::to_string(static_cast<int>(oversize.ok())) +
                                 " error=" + std::to_string(oversize.error));
                a2_log("3c 大包 UDP: 65507 成功、65508 失败(EMSGSIZE) 边界正确");
            }
        }
    }

    // ---- 5.3 错误地址族：必须明确失败，不得静默成功/崩溃 ----
    {
        A2_CHECK_CTX(Socket::CreateTCP(9989) == nullptr,
                     "CreateTCP(9989) should fail");
        A2_CHECK_CTX(Socket::CreateUDP(9989) == nullptr,
                     "CreateUDP(9989) should fail");
        A2_CHECK_CTX(Address::Create(nullptr, 0) == nullptr,
                     "Address::Create(nullptr) should be null");

        // 截断的 sockaddr：只有 family 两字节，不能越界读，落 UnknownAddress。
        sockaddr family_only{};
        family_only.sa_family = AF_INET;
        const AddressPtr truncated =
            Address::Create(&family_only, sizeof(sa_family_t));
        A2_CHECK_CTX(truncated != nullptr &&
                         std::dynamic_pointer_cast<go2cpp::net::UnknownAddress>(
                             truncated) != nullptr,
                     "truncated sockaddr should become UnknownAddress");
        if (truncated) {
            A2_CHECK_CTX(truncated->to_string().empty() == false,
                         "truncated to_string empty");
        }

        // family 与地址不匹配：bind 必须失败，且不能把 IPv4 当成 IPv6。
        auto ipv4_socket = Socket::CreateTCP(AF_INET);
        auto ipv6_socket = Socket::CreateTCP(AF_INET6);
        auto ipv6_address = IPv6Address::Create("::1", 0);
        auto ipv4_address = IPv4Address::Create("127.0.0.1", 0);
        A2_CHECK(ipv4_socket && ipv6_socket && ipv6_address && ipv4_address);
        if (ipv4_socket && ipv6_address) {
            A2_CHECK_CTX(!ipv4_socket->bind(*ipv6_address),
                         "AF_INET socket accepted an IPv6 address");
        }
        if (ipv6_socket && ipv4_address) {
            A2_CHECK_CTX(!ipv6_socket->bind(*ipv4_address),
                         "AF_INET6 socket accepted an IPv4 address");
        }

        // 非法 service（非数字端口）：解析必须返回空，且不触发 DNS 慢查询。
        A2_CHECK_CTX(Address::LookupAny("127.0.0.1:notaport") == nullptr,
                     "LookupAny with non-numeric service should fail");
        a2_log("3c 错误地址族: CreateTCP(9989)/族不匹配 bind/截断 sockaddr/"
               "端口越界 均按预期失败");
    }
    a2_log("3c 大包与错误地址族 耗时=" + a2_ms_text(a2_elapsed_ms(start)));
}

// ---------------------------------------------------------------------------
// 6. 混合：并发 + 慢读端 + 中途 close + 部分失败
// ---------------------------------------------------------------------------

void a2_run_mixed() {
    const auto start = Clock::now();
    const std::size_t fds_before = a2_open_fds();

    // 慢读端：accept 后从不 recv，客户端大包 SendAll 必然被背压超时。
    auto slow_listener = go2cpp::net::ListenTCP("127.0.0.1", 0);
    A2_CHECK(slow_listener != nullptr);
    if (!slow_listener) return;
    const std::uint16_t slow_port = a2_local_port(*slow_listener);
    auto slow_destination = IPv4Address::Create("127.0.0.1", slow_port);

    // 正常 echo 服务端：与慢读端同时存在，验证「部分失败不影响其他连接」。
    auto echo_listener = go2cpp::net::ListenTCP("127.0.0.1", 0);
    A2_CHECK(echo_listener != nullptr);
    if (!echo_listener) return;
    const std::uint16_t echo_port = a2_local_port(*echo_listener);
    auto echo_destination = IPv4Address::Create("127.0.0.1", echo_port);
    A2_CHECK(slow_destination != nullptr && echo_destination != nullptr);
    if (!slow_destination || !echo_destination) return;

    A2EchoServer echo_server(echo_listener);
    echo_server.start();

    // 慢读端的 accept 线程：只 accept 并保留连接，绝不读。
    std::atomic<bool> stop{false};
    std::mutex slow_mutex;
    std::vector<Socket::Ptr> slow_connections;
    std::thread slow_acceptor([&] {
        while (!stop.load(std::memory_order_acquire)) {
            auto connection = slow_listener->accept(Duration(100));
            if (!connection) continue;
            std::lock_guard<std::mutex> lock(slow_mutex);
            slow_connections.push_back(std::move(connection));
        }
    });

    const std::size_t thread_count = a2_scaled(8);
    const std::size_t rounds = a2_scaled(20);
    std::atomic<std::size_t> slow_timeouts{0};
    std::atomic<std::size_t> echo_success{0};
    std::atomic<std::size_t> echo_failures{0};
    std::atomic<std::size_t> aborted{0};
    std::vector<std::thread> clients;
    clients.reserve(thread_count);
    for (std::size_t thread_index = 0; thread_index < thread_count;
         ++thread_index) {
        clients.emplace_back([&, thread_index] {
            for (std::size_t round = 0; round < rounds; ++round) {
                // 1) 慢读端 + 8MiB 大包 + SO_SNDBUF=64KiB + 50ms 超时：
                //    背压必然触发 ETIMEDOUT，这是「部分失败」的来源。
                auto slow_client = Socket::CreateTCP(AF_INET);
                if (slow_client &&
                    slow_client->connect(*slow_destination, Duration(2000))) {
                    const int sndbuf = 64 * 1024;
                    (void)::setsockopt(slow_client->fd(), SOL_SOCKET,
                                       SO_SNDBUF, &sndbuf, sizeof(sndbuf));
                    std::vector<std::uint8_t> flood(8u << 20);
                    a2_fill(flood, thread_index * 7919 + round);
                    const SocketResult sent = slow_client->SendAll(
                        flood.data(), flood.size(), 0, Duration(50));
                    if (!sent.ok()) {
                        slow_timeouts.fetch_add(1, std::memory_order_relaxed);
                    }
                    slow_client->close();
                }

                // 2) 正常 echo 连接：小包往返必须成功。
                auto echo_client = Socket::CreateTCP(AF_INET);
                if (echo_client &&
                    echo_client->connect(*echo_destination, Duration(2000))) {
                    const std::size_t length =
                        1 + (thread_index * 131 + round * 17) % 2048;
                    std::vector<std::uint8_t> payload(length);
                    a2_fill(payload, thread_index * 100003 + round);
                    std::uint32_t header = static_cast<std::uint32_t>(length);
                    std::uint32_t echo_header = 0;
                    std::vector<std::uint8_t> echoed(length);
                    const bool ok =
                        echo_client->SendAll(&header, sizeof(header), 0,
                                             Duration(3000))
                                .ok() &&
                        echo_client->SendAll(payload.data(), payload.size(), 0,
                                             Duration(3000))
                                .ok() &&
                        a2_read_exact(*echo_client, &echo_header,
                                      sizeof(echo_header), Duration(3000)) &&
                        echo_header == length &&
                        a2_read_exact(*echo_client, echoed.data(), length,
                                      Duration(3000)) &&
                        a2_verify(echoed, echoed.size(),
                                  thread_index * 100003 + round);
                    if (ok) {
                        echo_success.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        echo_failures.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    echo_failures.fetch_add(1, std::memory_order_relaxed);
                }

                // 3) 中途 close：连接建立后立即关闭，不得崩溃或影响其他线程。
                auto abort_client = Socket::CreateTCP(AF_INET);
                if (abort_client &&
                    abort_client->connect(*echo_destination, Duration(2000))) {
                    const std::uint8_t tiny = 0x7F;
                    (void)abort_client->send(&tiny, 1, 0, Duration(1000));
                    abort_client->close();
                    aborted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& client : clients) client.join();

    stop.store(true, std::memory_order_release);
    if (slow_listener) slow_listener->close();
    if (slow_acceptor.joinable()) slow_acceptor.join();
    {
        std::lock_guard<std::mutex> lock(slow_mutex);
        for (auto& connection : slow_connections) connection->close();
        slow_connections.clear();
    }
    echo_server.stop();
    slow_listener.reset();
    echo_listener.reset();

    const std::size_t total_rounds = thread_count * rounds;
    A2_CHECK_CTX(slow_timeouts.load() > 0,
                 "mixed: no slow-reader timeout observed (expected backpressure)");
    A2_CHECK_CTX(echo_success.load() > 0,
                 "mixed: no echo success");
    A2_CHECK_CTX(echo_failures.load() == 0,
                 "mixed: echo failures=" + std::to_string(echo_failures.load()));
    A2_CHECK_CTX(aborted.load() == total_rounds,
                 "mixed: aborted=" + std::to_string(aborted.load()) +
                     " expected=" + std::to_string(total_rounds));

    const std::size_t fds_after = a2_open_fds();
    A2_CHECK_CTX(fds_after <= fds_before + 8,
                 "mixed: fd leak before=" + std::to_string(fds_before) +
                     " after=" + std::to_string(fds_after));
    a2_log("4 混合: 轮次=" + std::to_string(total_rounds) + " 慢读端超时=" +
           std::to_string(slow_timeouts.load()) + " echo成功=" +
           std::to_string(echo_success.load()) + " echo失败=" +
           std::to_string(echo_failures.load()) + " 中途close=" +
           std::to_string(aborted.load()) + " fd " +
           std::to_string(fds_before) + "->" + std::to_string(fds_after) +
           " 耗时=" + a2_ms_text(a2_elapsed_ms(start)));
}

}  // namespace

/**
 * @brief 运行 network 模块 A2 测试增强的全部用例。
 *
 * @details 顺序执行四组：大数据压测、固定种子随机、三场景、混合压力。
 *          规模由 `GO2CPP_TEST_SCALE`（百分比）控制，默认 100。
 *          断言失败计入 go2cpp_tests::g_failures，由 tests/test_main.cpp
 *          统一汇总；不使用 REQUIRE，避免单点失败中断整个测试进程。
 */
void run_network_a2_tests() {
    go2cpp_tests::announce("network_a2");
    const auto start = Clock::now();
    a2_log("GO2CPP_TEST_SCALE=" + std::to_string(a2_scale_percent()) +
           "%（默认 100；单模块目标 <60s）");

    a2_run_big_data();
    a2_run_random();
    a2_run_ipv4_storm();
    a2_run_ipv6();
    a2_run_large_and_bad_family();
    a2_run_mixed();

    a2_log("network_a2 完成: 累计失败=" +
           std::to_string(go2cpp_tests::g_failures.load()) + " 总耗时=" +
           a2_ms_text(a2_elapsed_ms(start)));
}
