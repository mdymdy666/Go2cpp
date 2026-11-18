// platform net_types 长度守卫测试（大任务 4 · platform P1：size_t -> int 截断）
//
// 背景：include/go2cpp/platform/net_types.hpp 的全局 Send/Recv/SendTo/RecvFrom
// 在 Windows 分支曾把 std::size_t 长度直接 static_cast<int>：bytes > INT_MAX
// 时按模 2^32 截断成负数（WSAEINVAL）或错误的小长度（静默只发/收一部分）。
// 修复后 Windows 分支统一走 go2cpp::platform::detail::TryNarrowWinsockLength：
// 超界返回 -1，WSAGetLastError()=WSAEMSGSIZE、errno=EINVAL；POSIX 分支不变
// （长度原样交给内核，不引入人为上限）。
//
// 覆盖：
//   1. 收窄内核边界（全平台可跑）：0 / 1 / INT_MAX / INT_MAX+1 / SIZE_MAX；
//      越界返回 false 且不改写输出；并断言旧的直接 cast 确实得到负长度。
//   2. POSIX 分支不受影响（Linux，-Wl,--wrap=send,--wrap=recv 探针）：
//      Send/Recv 把 INT_MAX+1、SIZE_MAX 原样转发给内核，不提前返回 EINVAL。
//   3. Windows 分支真实入口（仅 _WIN32 编译并运行）：Send/Recv/SendTo/
//      RecvFrom 超限返回 -1 + WSAEMSGSIZE + EINVAL；INT_MAX 恰好放行
//      （用无效句柄，守卫在系统调用前，不会真的收发）。
//   4. 正常长度回归：socketpair 上 Send/Recv 往返数据一致。
//
// WSL/Linux 只能实测 1、2、4；3 是条件编译用例，需 Windows 实机运行。
//
// 构建：cmake -S tests/platform -B .build-t4-platform -DCMAKE_BUILD_TYPE=Release
//       cmake --build .build-t4-platform -j
//       ctest --test-dir .build-t4-platform --output-on-failure -R platform
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>

#if !defined(_WIN32)
#include <sys/socket.h>
#if defined(GO2CPP_TEST_WRAP_SEND)
#include <sys/syscall.h>
#endif
#include <unistd.h>
#endif

#include "go2cpp/platform/net_types.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__,    \
                         __LINE__, #cond);                                \
        }                                                                 \
    } while (0)

using go2cpp::platform::detail::TryNarrowWinsockLength;

// ---- 1. 收窄内核：全平台可跑 ---------------------------------------------
void TestNarrowKernel() {
    int narrowed = -7;
    CHECK(TryNarrowWinsockLength(0, narrowed));
    CHECK(narrowed == 0);
    CHECK(TryNarrowWinsockLength(1, narrowed));
    CHECK(narrowed == 1);
    CHECK(TryNarrowWinsockLength(static_cast<std::size_t>(INT_MAX), narrowed));
    CHECK(narrowed == INT_MAX);

    // 超界：必须返回 false，且不改写输出（调用方据此返回明确错误）。
    narrowed = 12345;
    CHECK(!TryNarrowWinsockLength(static_cast<std::size_t>(INT_MAX) + 1, narrowed));
    CHECK(narrowed == 12345);
    narrowed = 12345;
    CHECK(!TryNarrowWinsockLength(std::numeric_limits<std::size_t>::max(), narrowed));
    CHECK(narrowed == 12345);

    // 旧的直接 cast 正是缺陷来源：INT_MAX+1 变成 INT_MIN（负长度）。
    CHECK(static_cast<int>(static_cast<std::size_t>(INT_MAX) + 1) == INT_MIN);
}

#if !defined(_WIN32)
#if defined(GO2CPP_TEST_WRAP_SEND)
// --wrap=send/recv 探针：记录 POSIX 分支实际交给内核的长度。
// 探针关闭时透传：用裸 syscall 实现 send/recv，避免在 __wrap_* 内调
// ::send/::recv 被链接器再次 wrap 成自身（无限递归）。
bool g_probe_enabled = false;
int g_probe_send_calls = 0;
int g_probe_recv_calls = 0;
std::size_t g_probe_send_len = 0;
std::size_t g_probe_recv_len = 0;

extern "C" ssize_t __wrap_send(int fd, const void* buffer, std::size_t length, int flags) {
    if (g_probe_enabled) {
        ++g_probe_send_calls;
        g_probe_send_len = length;
        return static_cast<ssize_t>(length);  // 假装全部发送，不碰 buffer
    }
    return static_cast<ssize_t>(::syscall(SYS_sendto, fd, buffer, length,
                                         static_cast<unsigned int>(flags),
                                         static_cast<const ::sockaddr*>(nullptr), 0));
}

extern "C" ssize_t __wrap_recv(int fd, void* buffer, std::size_t length, int flags) {
    if (g_probe_enabled) {
        ++g_probe_recv_calls;
        g_probe_recv_len = length;
        return 0;  // 假装无数据/对端关闭
    }
    return static_cast<ssize_t>(::syscall(SYS_recvfrom, fd, buffer, length,
                                         static_cast<unsigned int>(flags),
                                         static_cast<::sockaddr*>(nullptr),
                                         static_cast<::socklen_t*>(nullptr)));
}
#endif

// ---- 4. 正常长度回归 ------------------------------------------------------
void TestNormalRoundTrip() {
    int fds[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
    if (fds[0] < 0 || fds[1] < 0) {
        return;
    }

    char out[4096];
    for (std::size_t i = 0; i < sizeof(out); ++i) {
        out[i] = static_cast<char>(i & 0x7f);
    }
    const ssize_t sent = Send(fds[0], out, sizeof(out), 0);
    CHECK(sent == static_cast<ssize_t>(sizeof(out)));

    char in[4096] = {};
    std::size_t total = 0;
    while (total < sizeof(in)) {
        const ssize_t got = Recv(fds[1], in + total, sizeof(in) - total, 0);
        CHECK(got > 0);
        if (got <= 0) {
            break;
        }
        total += static_cast<std::size_t>(got);
    }
    CHECK(total == sizeof(in));
    CHECK(std::memcmp(out, in, sizeof(out)) == 0);
    (void)::close(fds[0]);
    (void)::close(fds[1]);
}

// ---- 2. POSIX 分支不受影响 ------------------------------------------------
void TestPosixBranchForwardsWithoutLimit() {
#if defined(GO2CPP_TEST_WRAP_SEND)
    // 探针拦截，不进入内核：fd 可以是任意值。
    const int kFakeFd = 0x7f00;
    char byte = 0;

    auto probe_send = [&](std::size_t length) -> ssize_t {
        g_probe_send_calls = 0;
        g_probe_enabled = true;
        const ssize_t result = Send(kFakeFd, &byte, length, 0);
        g_probe_enabled = false;
        CHECK(g_probe_send_calls == 1);
        CHECK(g_probe_send_len == length);
        return result;
    };
    auto probe_recv = [&](std::size_t length) -> ssize_t {
        g_probe_recv_calls = 0;
        g_probe_enabled = true;
        const ssize_t result = Recv(kFakeFd, &byte, length, 0);
        g_probe_enabled = false;
        CHECK(g_probe_recv_calls == 1);
        CHECK(g_probe_recv_len == length);
        return result;
    };

    const std::size_t over = static_cast<std::size_t>(INT_MAX) + 1;
    const std::size_t huge = std::numeric_limits<std::size_t>::max();

    // POSIX 分支把超长请求原样交给内核：不提前 EINVAL、不截断。
    CHECK(probe_send(over) == static_cast<ssize_t>(over));
    CHECK(probe_recv(over) == 0);
    (void)probe_send(huge);
    (void)probe_recv(huge);
    CHECK(g_probe_send_len == huge);
    CHECK(g_probe_recv_len == huge);
#else
    // 非 Linux/非 GNU 链接器：没有 --wrap 探针，跳过该维度的直接断言；
    // 收窄内核用例已覆盖 Windows 分支的边界语义。
#endif
}
#endif  // !_WIN32

#if defined(_WIN32)
// ---- 3. Windows 分支真实入口（仅 Windows 实机执行） -----------------------
void TestWindowsGuard() {
    char buffer[8] = {0};
    const SocketHandle invalid = kInvalidSocket;
    const std::size_t over = static_cast<std::size_t>(INT_MAX) + 1;

    // 超 INT_MAX：守卫在系统调用之前，不碰无效句柄，直接明确失败。
    errno = 0;
    ::WSASetLastError(0);
    CHECK(Send(invalid, buffer, over, 0) == -1);
    CHECK(::WSAGetLastError() == WSAEMSGSIZE);
    CHECK(errno == EINVAL);

    errno = 0;
    ::WSASetLastError(0);
    CHECK(Recv(invalid, buffer, over, 0) == -1);
    CHECK(::WSAGetLastError() == WSAEMSGSIZE);
    CHECK(errno == EINVAL);

    errno = 0;
    ::WSASetLastError(0);
    CHECK(SendTo(invalid, buffer, over, 0, nullptr, 0) == -1);
    CHECK(::WSAGetLastError() == WSAEMSGSIZE);
    CHECK(errno == EINVAL);

    errno = 0;
    ::WSASetLastError(0);
    CHECK(RecvFrom(invalid, buffer, over, 0, nullptr, nullptr) == -1);
    CHECK(::WSAGetLastError() == WSAEMSGSIZE);
    CHECK(errno == EINVAL);

    // INT_MAX 恰好可表示：守卫放行、进入 winsock；无效句柄 -> WSAENOTSOCK。
    errno = 0;
    ::WSASetLastError(0);
    CHECK(Send(invalid, buffer, static_cast<std::size_t>(INT_MAX), 0) == -1);
    CHECK(::WSAGetLastError() == WSAENOTSOCK);
}
#endif

}  // namespace

int main() {
    TestNarrowKernel();
#if !defined(_WIN32)
    TestNormalRoundTrip();
    TestPosixBranchForwardsWithoutLimit();
#else
    TestWindowsGuard();
#endif
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
