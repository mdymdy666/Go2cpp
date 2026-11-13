/**
 * @file test_network_cross.cpp
 * @brief Cross-platform semantic tests for go2cpp::network (second suite).
 *
 * ## Why this file exists
 * tests/network/test_io.cpp, test_network.cpp and test_sse.cpp are excluded
 * from the Windows build by `if (NOT WIN32)` in cmake/Go2CppTests.cmake, so
 * the whole network module has ZERO test coverage on Windows -- including the
 * recently fixed Windows-only bugs. This file is the cross-platform guard for
 * the highest-value gaps:
 *
 * 1. R1: `WsaPollBackend::wait(..., timeout_ms = 0)` used to spin forever
 *    (slice == 0, remaining never decreased -> 100% CPU, never returns).
 *    Guard: one `wait(0)` call inside a 500 ms sleep window; the call must
 *    return, and the process CPU delta must stay below 20% of the window.
 * 2. R6: the poll window used to be selected once before the slice loop, so
 *    with more registrations than the output capacity the tail fd starved.
 *    Guard: 300 registrations, capacity 256, only the LAST fd readable;
 *    `wait` must return exactly that token.
 * 3. `EnsureWinsock()` contract (new mechanism, previously untested):
 *    idempotence, exactly one `WSAStartup`, and every native Winsock entry
 *    point initialising itself in a fresh process. Each probe runs in a
 *    separate child process, because the very first socket call initialises
 *    the whole process.
 * 4. `ListenTCP` must apply SO_EXCLUSIVEADDRUSE (Windows) / SO_REUSEADDR
 *    (Linux) at the network layer, and a second listener on the same port
 *    must fail.
 * 5. `Address::Lookup` -- localhost, an invalid numeric host (fast failure,
 *    no DNS timeout) and IPv6.
 *
 * ## Regression value (what breaks each check)
 * - Drop the `timeout_ms == 0` fast path in io_backend_wsa_poll.cpp -> R1
 *   watchdog fires and the CPU delta jumps to ~100% of the window.
 * - Move the rotating window selection out of the slice loop -> R6 returns 0
 *   after the timeout instead of the tail token.
 * - Replace `std::call_once` with a bare `WSAStartup` per call -> the
 *   idempotence child sees a reference count > 1 after one WSACleanup.
 * - Drop `EnsureWinsock()` from CreateTCP / CreateUDP / Lookup / backend
 *   initialise -> the corresponding child process fails with 10093.
 * - Drop `platform::SetReuseAddr` from `ListenTCP`, or truncate the 64-bit
 *   SOCKET to int and make the setsockopt fail -> the getsockopt assertion
 *   sees the option as 0.
 *
 * ## Platform differences
 * The same source file builds and runs on Linux and Windows. Platform
 * differences are handled with `#if defined(_WIN32)` *inside* the tests; no
 * whole test is excluded. VS2019/VS2022 on a 936 code page parse comments as
 * GBK, so this file is intentionally pure ASCII (no BOM, no non-ASCII bytes).
 *
 * ## Known gap (documented, not faked)
 * `WSAStartup` failure cannot be injected: `EnsureWinsock()` uses
 * `std::call_once` and calls `WSAStartup(MAKEWORD(2, 2))` directly, and no
 * hook exists in the library. The "failure path sets errno AND
 * WSAGetLastError" branch therefore has NO test coverage. The de-initialised
 * child cases below cover the equivalent observable contract: with the
 * provider torn down, every entry point must fail gracefully (return
 * null/false/a negative error code) instead of crashing.
 */
#include "go2cpp/platform/net_types.hpp"

#include "go2cpp/network/address.hpp"
#include "go2cpp/network/io_backend.hpp"
#include "go2cpp/network/socket.hpp"

namespace go2cpp::net {
// Defined in src/network/socket.cpp. The declaration also lives in the
// internal header src/network/winsock_init.hpp, which is deliberately not
// on the public include path; repeating the declaration here keeps this
// test free of a src/ include dependency. The linker enforces signature
// equality (noexcept included).
bool EnsureWinsock() noexcept;
}  // namespace go2cpp::net

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                 \
    } while (0)

#define CHECK_MSG(cond, ...)                                              \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);              \
            std::printf(__VA_ARGS__);                                     \
            std::printf("\n");                                            \
        }                                                                 \
    } while (0)

using U64 = unsigned long long;

std::uint64_t NowNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/// Process-wide CPU time in nanoseconds (kernel + user, all threads).
/// Windows: GetProcessTimes reports 100 ns units, but the value is only refreshed
/// once per scheduler tick (~15.6 ms by default), so a 500 ms busy loop shows up as
/// ~500 ms while a single syscall shows up as 0. That is fine for this guard: the
/// pre-fix R1 bug burns 500 ms (32 ticks) against a 100 ms budget. Linux:
/// CLOCK_PROCESS_CPUTIME_ID has real nanosecond resolution. std::clock() is
/// deliberately NOT used: on MSVC it is limited to CLOCKS_PER_SEC == 1000.
std::uint64_t ProcessCpuNs() {
#if defined(_WIN32)
    FILETIME creation{};
    FILETIME exit_time{};
    FILETIME kernel{};
    FILETIME user{};
    if (::GetProcessTimes(::GetCurrentProcess(), &creation, &exit_time, &kernel,
                          &user) == 0) {
        return 0;
    }
    const auto to_ns = [](const FILETIME& value) -> std::uint64_t {
        ULARGE_INTEGER ticks{};
        ticks.LowPart = value.dwLowDateTime;
        ticks.HighPart = value.dwHighDateTime;
        return static_cast<std::uint64_t>(ticks.QuadPart) * 100ULL;
    };
    return to_ns(kernel) + to_ns(user);
#else
    struct timespec value {};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &value) != 0) return 0;
    return static_cast<std::uint64_t>(value.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(value.tv_nsec);
#endif
}

// ---------------------------------------------------------------------------
// 1. Default backend (covers the "wsa_poll was never registered" fix on
//    Windows, where test_io.cpp has never run).
// ---------------------------------------------------------------------------
void TestDefaultBackend() {
    auto backend = go2cpp::io::CreateBackend();
    CHECK_MSG(backend != nullptr, "default backend factory returned null");
    if (!backend) return;

#if defined(_WIN32)
    CHECK_MSG(go2cpp::io::DefaultBackendName() == "wsa_poll",
              "DefaultBackendName=%s (expected wsa_poll)",
              go2cpp::io::DefaultBackendName().c_str());
#else
    CHECK_MSG(go2cpp::io::DefaultBackendName() == "epoll",
              "DefaultBackendName=%s (expected epoll)",
              go2cpp::io::DefaultBackendName().c_str());
#endif

    int initialize_error = -1;
    CHECK_MSG(backend->initialize(&initialize_error),
              "backend initialize failed error=%d", initialize_error);

    go2cpp::io::BackendEvent event{};
    const int rc = backend->wait(&event, 1, 0);
    CHECK_MSG(rc == 0, "empty registry wait(0) returned %d (expected 0)", rc);
}

// ---------------------------------------------------------------------------
// 2. EnsureWinsock contract. Every probe runs in a fresh child process: the
//    first socket call initialises the process, so per-entry-point isolation
//    is only possible across process boundaries.
// ---------------------------------------------------------------------------
int ChildIdempotent3() {
    for (int index = 0; index < 3; ++index) {
        if (!go2cpp::net::EnsureWinsock()) return 11;
    }
#if defined(_WIN32)
    // WSAStartup must have been called exactly once: one WSACleanup must take
    // the provider back to "not initialised" (10093). More than one startup
    // call would leave the reference count above zero and socket() would work.
    if (::WSACleanup() != 0) return 12;
    const SOCKET probe = ::socket(AF_INET, SOCK_STREAM, 0);
    if (probe != INVALID_SOCKET) {
        ::closesocket(probe);
        return 13;
    }
    if (::WSAGetLastError() != WSANOTINITIALISED) return 14;
#endif
    return 0;
}

int ChildCreateTcp() {
    auto socket = go2cpp::net::Socket::CreateTCP();
    return (socket && socket->valid()) ? 0 : 20;
}

int ChildCreateUdp() {
    auto socket = go2cpp::net::Socket::CreateUDP();
    return (socket && socket->valid()) ? 0 : 21;
}

int ChildLookup() {
    auto address = go2cpp::net::Address::LookupAny("localhost:80");
    return address ? 0 : 22;
}

int ChildBackend() {
    auto backend = go2cpp::io::CreateBackend();
    if (!backend) return 23;
    int error = 0;
    if (!backend->initialize(&error)) return 24;
    go2cpp::io::BackendEvent event{};
    return backend->wait(&event, 1, 0) == 0 ? 0 : 25;
}

int ChildBindListen() {
    auto socket = go2cpp::net::Socket::CreateTCP();
    if (!socket) return 26;
    auto address = go2cpp::net::IPv4Address::Create("127.0.0.1", 0);
    if (!address) return 27;
    if (!socket->bind(*address)) return 28;
    if (!socket->listen(16)) return 29;
    return 0;
}

int ChildConnect() {
    auto socket = go2cpp::net::Socket::CreateTCP();
    if (!socket) return 30;
    auto address = go2cpp::net::Address::LookupAny("127.0.0.1:1");
    if (!address) return 31;
    errno = 0;
    if (socket->connect(*address, std::chrono::milliseconds(200))) return 32;
    // The connection MUST fail (nothing listens on port 1) and MUST report an
    // explicit error instead of silently returning false.
    if (errno == 0) return 33;
    return 0;
}

int ChildAccept() {
    auto socket = go2cpp::net::Socket::CreateTCP();
    auto address = go2cpp::net::IPv4Address::Create("127.0.0.1", 0);
    if (!socket || !address) return 34;
    if (!socket->bind(*address)) return 35;
    if (!socket->listen(16)) return 36;
    errno = 0;
    auto connection = socket->accept(std::chrono::milliseconds(0));
    if (connection) return 37;
    if (errno == 0) return 38;
    return 0;
}

#if defined(_WIN32)
// De-initialised cases: tear the provider down after EnsureWinsock(), then
// check that each entry point fails gracefully instead of crashing.
int ChildDeinitCreateTcp() {
    if (!go2cpp::net::EnsureWinsock()) return 41;
    if (::WSACleanup() != 0) return 42;
    return go2cpp::net::Socket::CreateTCP() == nullptr ? 0 : 43;
}

int ChildDeinitCreateUdp() {
    if (!go2cpp::net::EnsureWinsock()) return 44;
    if (::WSACleanup() != 0) return 45;
    return go2cpp::net::Socket::CreateUDP() == nullptr ? 0 : 46;
}

int ChildDeinitLookup() {
    if (!go2cpp::net::EnsureWinsock()) return 47;
    if (::WSACleanup() != 0) return 48;
    return go2cpp::net::Address::LookupAny("localhost:80") == nullptr ? 0 : 49;
}

int ChildDeinitWait() {
    if (!go2cpp::net::EnsureWinsock()) return 51;
    if (::WSACleanup() != 0) return 52;
    auto backend = go2cpp::io::CreateBackend();
    if (!backend) return 53;
    int error = 0;
    if (!backend->initialize(&error)) return 54;
    // A non-zero fake handle forces wait() to reach WSAPoll(); with the
    // provider torn down the call must return a negative errno value.
    backend->add_or_modify(static_cast<SocketHandle>(0x1234), 0x01U, 1,
                           false);
    go2cpp::io::BackendEvent event{};
    return backend->wait(&event, 1, 0) < 0 ? 0 : 55;
}
#endif

int RunChildCase(const char* name) {
    const std::string case_name(name);
    if (case_name == "idempotent3") return ChildIdempotent3();
    if (case_name == "create_tcp") return ChildCreateTcp();
    if (case_name == "create_udp") return ChildCreateUdp();
    if (case_name == "lookup") return ChildLookup();
    if (case_name == "backend") return ChildBackend();
    if (case_name == "bind_listen") return ChildBindListen();
    if (case_name == "connect") return ChildConnect();
    if (case_name == "accept") return ChildAccept();
#if defined(_WIN32)
    if (case_name == "deinit_create_tcp") return ChildDeinitCreateTcp();
    if (case_name == "deinit_create_udp") return ChildDeinitCreateUdp();
    if (case_name == "deinit_lookup") return ChildDeinitLookup();
    if (case_name == "deinit_wait") return ChildDeinitWait();
#endif
    return 90;
}

std::string SelfPath() {
#if defined(_WIN32)
    char buffer[32768]{};
    const DWORD length = ::GetModuleFileNameA(
        nullptr, buffer, static_cast<DWORD>(sizeof(buffer)));
    return length > 0 ? std::string(buffer, static_cast<std::size_t>(length))
                      : std::string();
#else
    char buffer[4096]{};
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    return length > 0 ? std::string(buffer, static_cast<std::size_t>(length))
                      : std::string();
#endif
}

int RunChildProcess(const std::string& case_name) {
    const std::string self = SelfPath();
    if (self.empty()) return -2;
    std::string command = "\"" + self + "\" --winsock-child " + case_name;
#if defined(_WIN32)
    command += " > NUL 2>&1";
#else
    command += " > /dev/null 2>&1";
#endif
    const int status = std::system(command.c_str());
#if defined(_WIN32)
    return status;
#else
    if (!WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
#endif
}

void TestWinsockContract() {
    // Idempotence: repeated calls must keep returning true.
    CHECK(go2cpp::net::EnsureWinsock());
    CHECK(go2cpp::net::EnsureWinsock());
    CHECK(go2cpp::net::EnsureWinsock());

    // Every native entry point must initialise Winsock itself. A missing
    // EnsureWinsock() call fails here with 10093 in a fresh process.
    const char* clean_cases[] = {"create_tcp", "create_udp",  "lookup",
                                 "backend",    "bind_listen", "connect",
                                 "accept"};
    for (const char* case_name : clean_cases) {
        const int rc = RunChildProcess(case_name);
        CHECK_MSG(rc == 0,
                  "winsock child '%s' failed rc=%d (entry point did not "
                  "initialise Winsock or crashed)",
                  case_name, rc);
    }

#if defined(_WIN32)
    // Exactly one WSAStartup, plus graceful failure with the provider torn
    // down. Windows-only: POSIX has no provider reference count.
    const char* deinit_cases[] = {"idempotent3", "deinit_create_tcp",
                                  "deinit_create_udp", "deinit_lookup",
                                  "deinit_wait"};
    for (const char* case_name : deinit_cases) {
        const int rc = RunChildProcess(case_name);
        CHECK_MSG(rc == 0, "winsock child '%s' failed rc=%d", case_name, rc);
    }
#endif
}

// ---------------------------------------------------------------------------
// 3. Address::Lookup: localhost, invalid host, IPv6.
// ---------------------------------------------------------------------------
void TestDns() {
    CHECK(go2cpp::net::EnsureWinsock());

    auto local = go2cpp::net::Address::LookupAny("localhost:80");
    CHECK_MSG(local != nullptr, "LookupAny(localhost:80) returned null");
    if (local) {
        auto ip = std::dynamic_pointer_cast<go2cpp::net::IPAddress>(local);
        CHECK_MSG(ip != nullptr, "localhost resolved to a non-IP address");
        if (ip) {
            CHECK_MSG(ip->port() == 80, "localhost port=%u (expected 80)",
                      static_cast<unsigned>(ip->port()));
        }
    }

    // A syntactically invalid numeric host fails immediately (no DNS timeout).
    std::vector<go2cpp::net::Address::Ptr> results;
    const bool invalid_ok = go2cpp::net::Address::Lookup(
        results, "256.256.256.1:80", AF_UNSPEC, SOCK_STREAM, IPPROTO_TCP);
    CHECK_MSG(!invalid_ok, "Lookup(256.256.256.1:80) unexpectedly succeeded");
    CHECK_MSG(results.empty(), "Lookup(256.256.256.1:80) left %llu results",
              static_cast<U64>(results.size()));
    CHECK_MSG(go2cpp::net::Address::LookupAny("256.256.256.1:80") == nullptr,
              "LookupAny(256.256.256.1:80) returned non-null");

    // Ports must be range-checked BEFORE getaddrinfo: glibc silently truncates
    // "99999" to 34463 and maps "65536" to 0, so a caller would connect to the
    // wrong port while believing resolution succeeded. Boundaries: 0 and 65535
    // are legal, 65536 and 99999 must fail explicitly (no truncation).
    for (const char* host : {"127.0.0.1:0", "127.0.0.1:65535"}) {
        std::vector<go2cpp::net::Address::Ptr> boundary;
        const bool ok = go2cpp::net::Address::Lookup(boundary, host, AF_UNSPEC, SOCK_STREAM,
                                                     IPPROTO_TCP);
        CHECK_MSG(ok && !boundary.empty(), "Lookup(%s) failed", host);
        if (ok && !boundary.empty()) {
            auto ip = std::dynamic_pointer_cast<go2cpp::net::IPAddress>(boundary.front());
            CHECK_MSG(ip != nullptr, "Lookup(%s) returned a non-IP address", host);
            if (ip) {
                const std::uint16_t expected = std::strcmp(host, "127.0.0.1:0") == 0 ? 0 : 65535;
                CHECK_MSG(ip->port() == expected, "Lookup(%s) port=%u", host,
                          static_cast<unsigned>(ip->port()));
            }
        }
    }
    for (const char* host : {"127.0.0.1:65536", "127.0.0.1:99999"}) {
        std::vector<go2cpp::net::Address::Ptr> rejected;
        const bool ok = go2cpp::net::Address::Lookup(rejected, host, AF_UNSPEC, SOCK_STREAM,
                                                     IPPROTO_TCP);
        CHECK_MSG(!ok, "Lookup(%s) unexpectedly succeeded", host);
        CHECK_MSG(rejected.empty(), "Lookup(%s) left %llu results", host,
                  static_cast<U64>(rejected.size()));
        CHECK_MSG(go2cpp::net::Address::LookupAny(host) == nullptr,
                  "LookupAny(%s) returned non-null", host);
    }

    // IPv6: only assert success when the host can actually create an AF_INET6
    // socket; otherwise assert an explicit null instead of skipping.
#if defined(_WIN32)
    const SOCKET probe = ::socket(AF_INET6, SOCK_STREAM, 0);
    const bool has_ipv6 = probe != INVALID_SOCKET;
    if (has_ipv6) ::closesocket(probe);
#else
    const int probe = ::socket(AF_INET6, SOCK_STREAM, 0);
    const bool has_ipv6 = probe >= 0;
    if (has_ipv6) ::close(probe);
#endif
    auto v6 = go2cpp::net::Address::LookupAny("[::1]:0");
    if (v6) {
        CHECK_MSG(v6->family() == AF_INET6,
                  "[::1] resolved to family %d (expected AF_INET6)", v6->family());
    } else {
        // AI_ADDRCONFIG can filter loopback IPv6 on hosts with no IPv6 stack;
        // in that case a null result is the explicit, documented failure.
        CHECK_MSG(!has_ipv6,
                  "[::1] resolution failed although AF_INET6 sockets work");
    }
}

// ---------------------------------------------------------------------------
// 4. SO_EXCLUSIVEADDRUSE (Windows) / SO_REUSEADDR (Linux) at the network
//    layer, plus the port-hijack regression: a second ListenTCP on the same
//    port must fail.
// ---------------------------------------------------------------------------
void TestSocketOptions() {
    auto listener = go2cpp::net::ListenTCP("127.0.0.1", 0);
    CHECK_MSG(listener != nullptr, "ListenTCP(127.0.0.1:0) failed errno=%d", errno);
    if (!listener) return;

    int option = 0;
#if defined(_WIN32)
    int length = static_cast<int>(sizeof(option));
    const int rc = ::getsockopt(ToNative(listener->fd()), SOL_SOCKET,
                                SO_EXCLUSIVEADDRUSE,
                                reinterpret_cast<char*>(&option), &length);
    CHECK_MSG(rc == 0, "getsockopt(SO_EXCLUSIVEADDRUSE) rc=%d error=%d", rc,
              ::WSAGetLastError());
    CHECK_MSG(option != 0,
              "SO_EXCLUSIVEADDRUSE=%d: ListenTCP did not apply the lock "
              "(truncated SOCKET or missing SetReuseAddr?)", option);
#else
    socklen_t length = sizeof(option);
    const int rc =
        ::getsockopt(ToNative(listener->fd()), SOL_SOCKET, SO_REUSEADDR,
                     &option, &length);
    CHECK_MSG(rc == 0, "getsockopt(SO_REUSEADDR) rc=%d errno=%d", rc, errno);
    CHECK_MSG(option != 0, "SO_REUSEADDR=%d: ListenTCP did not apply it", option);
#endif

    auto ip = std::dynamic_pointer_cast<go2cpp::net::IPAddress>(
        listener->local_address());
    CHECK_MSG(ip != nullptr, "listener local_address is not an IP address");
    if (!ip) return;
    const std::uint16_t port = ip->port();
    CHECK_MSG(port != 0, "listener bound port is 0");

    auto second = go2cpp::net::ListenTCP("127.0.0.1", port);
    CHECK_MSG(second == nullptr,
              "a second ListenTCP on port %u succeeded (port hijack)",
              static_cast<unsigned>(port));
}

// ---------------------------------------------------------------------------
// 5. R6: rotating poll window. With more registrations than the output
//    capacity, the tail fd must still be reported. Before the fix the window
//    was chosen once, so fd #300 was never polled and wait() timed out.
// ---------------------------------------------------------------------------
void TestRotation() {
    auto backend = go2cpp::io::CreateBackend();
    CHECK_MSG(backend != nullptr, "R6: default backend unavailable");
    if (!backend) return;
    int initialize_error = 0;
    CHECK_MSG(backend->initialize(&initialize_error),
              "R6: backend initialize failed error=%d", initialize_error);

    constexpr std::size_t kFds = 300;
    constexpr std::size_t kCapacity = 256;

    std::vector<go2cpp::net::Socket::Ptr> sockets;
    sockets.reserve(kFds);
    std::uint16_t last_port = 0;
    for (std::size_t index = 0; index < kFds; ++index) {
        auto socket = go2cpp::net::Socket::CreateUDP();
        if (!socket) {
            CHECK_MSG(false, "R6: CreateUDP failed at index %llu",
                      static_cast<U64>(index));
            break;
        }
        auto bind_address = go2cpp::net::IPv4Address::Create("127.0.0.1", 0);
        if (!bind_address || !socket->bind(*bind_address)) {
            CHECK_MSG(false, "R6: bind failed at index %llu errno=%d",
                      static_cast<U64>(index), errno);
            break;
        }
        auto ip = std::dynamic_pointer_cast<go2cpp::net::IPAddress>(
            socket->local_address());
        if (!ip) {
            CHECK_MSG(false, "R6: local_address failed at index %llu",
                      static_cast<U64>(index));
            break;
        }
        if (index + 1 == kFds) last_port = ip->port();
        const int rc = backend->add_or_modify(
            socket->fd(), 0x01U, static_cast<std::uint64_t>(index + 1), false);
        if (rc != 0) {
            CHECK_MSG(false, "R6: add_or_modify rc=%d at index %llu", rc,
                      static_cast<U64>(index));
            break;
        }
        sockets.push_back(std::move(socket));
    }
    CHECK_MSG(sockets.size() == kFds, "R6: registered %llu of %llu sockets",
              static_cast<U64>(sockets.size()), static_cast<U64>(kFds));
    if (sockets.size() != kFds) return;

    auto sender = go2cpp::net::Socket::CreateUDP();
    auto destination = go2cpp::net::IPv4Address::Create("127.0.0.1", last_port);
    CHECK_MSG(sender != nullptr && destination != nullptr,
              "R6: sender setup failed");
    if (!sender || !destination) return;

    const char payload = 'x';
    const auto sent = sender->send_to(&payload, 1, *destination);
    CHECK_MSG(sent.ok() && sent.transferred == 1,
              "R6: send_to transferred=%lld error=%d",
              static_cast<long long>(sent.transferred), sent.error);
    if (!sent.ok()) return;

    std::vector<go2cpp::io::BackendEvent> events(kCapacity);
    const std::uint64_t started = NowNs();
    const int rc = backend->wait(events.data(), kCapacity, 2000);
    const std::uint64_t elapsed_ns = NowNs() - started;
    std::printf("[R6] registered=%llu capacity=%llu wait_rc=%d elapsed_us=%llu\n",
                static_cast<U64>(kFds), static_cast<U64>(kCapacity), rc,
                static_cast<U64>(elapsed_ns / 1000ULL));
    CHECK_MSG(rc == 1,
              "R6: wait returned %d (expected 1: tail fd starved, window fixed "
              "before the slice loop)", rc);
    if (rc == 1) {
        CHECK_MSG(events[0].token == static_cast<std::uint64_t>(kFds),
                  "R6: token=%llu (expected %llu, the last registered fd)",
                  static_cast<U64>(events[0].token), static_cast<U64>(kFds));
    }
}

// ---------------------------------------------------------------------------
// 6. R1: `wait(timeout_ms = 0)` must return immediately and must not burn CPU.
//
//    The measurement puts exactly ONE wait(0) call inside a 500 ms wall-clock
//    window. The main thread sleeps (it never spins), so the only possible CPU
//    consumer inside the window is that single call:
//      - before the fix the call spins forever   -> CPU ~= 500 ms (100%);
//      - after the fix it is one syscall         -> CPU ~= 1 ms.
//    A baseline window (sleep only) is measured first and subtracted, which
//    cancels job/scheduler noise from the isolate.py job object.
//
//    Note: a tight loop of 1000 wait(0) calls would legitimately consume ~100%
//    CPU even after the fix, so the 20% ratio is deliberately NOT measured over
//    a loop -- that would be a permanently red assertion.
// ---------------------------------------------------------------------------
void TestR1BusyLoop() {
    auto backend = go2cpp::io::CreateBackend();
    CHECK_MSG(backend != nullptr, "R1: default backend unavailable");
    if (!backend) return;
    int initialize_error = 0;
    CHECK_MSG(backend->initialize(&initialize_error),
              "R1: backend initialize failed error=%d", initialize_error);

    auto socket = go2cpp::net::Socket::CreateUDP();
    auto bind_address = go2cpp::net::IPv4Address::Create("127.0.0.1", 0);
    CHECK_MSG(socket != nullptr && bind_address != nullptr,
              "R1: socket setup failed");
    if (!socket || !bind_address) return;
    CHECK_MSG(socket->bind(*bind_address), "R1: bind failed errno=%d", errno);
    CHECK_MSG(backend->add_or_modify(socket->fd(), 0x01U, 1, false) == 0,
              "R1: add_or_modify failed");

    constexpr std::int64_t kWindowNs = 500LL * 1000LL * 1000LL;
    constexpr std::int64_t kCpuBudgetNs = kWindowNs / 5;  // 20% of the window

    // Baseline: the same wall-clock window with no wait() call at all.
    const std::uint64_t baseline_before = ProcessCpuNs();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const std::uint64_t baseline_after = ProcessCpuNs();
    const std::uint64_t baseline_cpu =
        baseline_after > baseline_before ? baseline_after - baseline_before : 0;

    // Measured: one wait(0) inside the window.
    std::atomic<bool> finished{false};
    std::atomic<int> result{-12345};
    std::atomic<std::int64_t> call_wall_ns{0};
    const std::uint64_t before = ProcessCpuNs();
    std::thread worker([&backend, &finished, &result, &call_wall_ns] {
        const std::uint64_t started = NowNs();
        go2cpp::io::BackendEvent event{};
        const int rc = backend->wait(&event, 1, 0);
        call_wall_ns.store(static_cast<std::int64_t>(NowNs() - started));
        result.store(rc, std::memory_order_release);
        finished.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const std::uint64_t after = ProcessCpuNs();
    const bool returned = finished.load(std::memory_order_acquire);
    if (returned) {
        worker.join();
    } else {
        // The backend is still spinning inside wait(); do not join and do not
        // destroy the backend/socket (the detached thread still uses them).
        worker.detach();
    }
    const std::uint64_t delta = after > before ? after - before : 0;
    const std::uint64_t measured_cpu = delta > baseline_cpu ? delta - baseline_cpu : 0;

    std::printf("[R1] returned=%d rc=%d call_wall_ns=%lld cpu_measured_ns=%llu "
                "cpu_baseline_ns=%llu window_ns=%lld\n",
                returned ? 1 : 0, result.load(),
                static_cast<long long>(call_wall_ns.load()),
                static_cast<U64>(measured_cpu), static_cast<U64>(baseline_cpu),
                static_cast<long long>(kWindowNs));

    CHECK_MSG(returned, "R1: wait(0) did not return within 500 ms (busy loop)");
    if (returned) {
        CHECK_MSG(result.load() == 0, "R1: wait(0) returned %d (expected 0)",
                  result.load());
        CHECK_MSG(call_wall_ns.load() < 10LL * 1000LL * 1000LL,
                  "R1: single wait(0) took %lld ns (>= 10 ms)",
                  static_cast<long long>(call_wall_ns.load()));
    }
    CHECK_MSG(static_cast<std::int64_t>(measured_cpu) < kCpuBudgetNs,
              "R1: process CPU delta %llu ns >= 20%% of the 500 ms window "
              "(baseline %llu ns)", static_cast<U64>(measured_cpu),
              static_cast<U64>(baseline_cpu));

    if (!returned) {
        // A live detached thread is still spinning inside wait(): do not
        // touch the backend again (the 1000x loop below would spin too) and
        // skip stack unwinding.
        std::printf("[network-cross] checks=%d failures=%d\n", g_checks,
                    g_failures);
        std::fflush(stdout);
        std::_Exit(g_failures == 0 ? 0 : 1);
    }

    // Auxiliary: 1000 non-blocking waits must be fast in total. This catches a
    // regression where wait(0) silently starts sleeping per call; it does not
    // use a CPU ratio (a tight loop legitimately runs at ~100% CPU).
    const std::uint64_t loop_started = NowNs();
    for (int index = 0; index < 1000; ++index) {
        go2cpp::io::BackendEvent event{};
        const int rc = backend->wait(&event, 1, 0);
        if (rc != 0) {
            CHECK_MSG(false, "R1: wait(0) loop returned %d at index %d", rc, index);
            break;
        }
    }
    const std::uint64_t loop_elapsed = NowNs() - loop_started;
    std::printf("[R1] 1000x wait(0) elapsed_ns=%llu\n",
                static_cast<U64>(loop_elapsed));
    CHECK_MSG(loop_elapsed < 200ULL * 1000ULL * 1000ULL,
              "R1: 1000 wait(0) calls took %llu ns (>= 200 ms)",
              static_cast<U64>(loop_elapsed));

}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--winsock-child") == 0) {
        return RunChildCase(argv[2]);
    }

    TestDefaultBackend();
    TestWinsockContract();
    TestDns();
    TestSocketOptions();
    TestRotation();
    TestR1BusyLoop();

    std::printf("[network-cross] checks=%d failures=%d\n", g_checks, g_failures);
    std::fflush(stdout);
    return g_failures == 0 ? 0 : 1;
}
