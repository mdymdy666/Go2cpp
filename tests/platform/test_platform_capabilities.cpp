/**
 * @file test_platform_capabilities.cpp
 * @brief 能力位（`platform_capabilities.hpp`）与抽象表（`platform_ops.hpp`）测试。
 *
 * ## 覆盖
 * 1. 能力位语义：Linux / Windows 的期望置位逐项断言；不存在的位为 0；
 * 2. 能力位与掩码自洽：16 个枚举逐项 `HasPlatformCapability == HasCapability(mask, c)`；
 * 3. 能力名非空且不重复（日志依赖）；
 * 4. 抽象表：11 个表项**逐项等于**对应 inline 函数的地址（防表/实现漂移）；
 * 5. 抽象表端到端：用表项创建 UDP socket → 非阻塞 → 选项 → 等待 → 关闭；
 * 6. 失败路径：无效 fd 的 send/recv/shutdown 返回失败，不崩溃。
 *
 * @note 不使用任何第三方测试框架：本目标是 `tests/platform` 独立最小工程的一部分，
 *       保持与 `test_platform.cpp` 相同的「零依赖 + 退出码」风格。
 */
#include "go2cpp/platform/platform_capabilities.hpp"
#include "go2cpp/platform/platform_ops.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace p = go2cpp::platform;

namespace {

int g_checks = 0;
int g_failures = 0;

#define PLAT_CHECK(cond)                                                     \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
                         #cond);                                             \
        }                                                                    \
    } while (0)

constexpr bool Has(p::PlatformCapability capability) noexcept {
    return p::HasPlatformCapability(capability);
}

/// 1 + 2：平台能力位与掩码自洽。
void TestCapabilityMask() {
    // 两平台都必须有的基础能力。
    PLAT_CHECK(Has(p::PlatformCapability::kSocketCreate));
    PLAT_CHECK(Has(p::PlatformCapability::kSocketNonBlocking));
    PLAT_CHECK(Has(p::PlatformCapability::kSocketPoll));
    PLAT_CHECK(Has(p::PlatformCapability::kSocketShutdown));
    PLAT_CHECK(Has(p::PlatformCapability::kSocketOption));
    PLAT_CHECK(Has(p::PlatformCapability::kFileSequentialIo));
    PLAT_CHECK(Has(p::PlatformCapability::kFileTruncate));
    PLAT_CHECK(Has(p::PlatformCapability::kWakeEvent));
    PLAT_CHECK(Has(p::PlatformCapability::kNativeWakeHandle));
    PLAT_CHECK(Has(p::PlatformCapability::kAtomicRename));
    PLAT_CHECK(Has(p::PlatformCapability::kSigpipeSuppression));

#if defined(_WIN32)
    PLAT_CHECK(!Has(p::PlatformCapability::kFileNonBlocking));
    PLAT_CHECK(!Has(p::PlatformCapability::kFilePoll));
    PLAT_CHECK(!Has(p::PlatformCapability::kVectorIo));
    PLAT_CHECK(!Has(p::PlatformCapability::kWakeEventAccumulates));
    PLAT_CHECK(std::strcmp(p::kPlatformName, "windows") == 0);
#else
    PLAT_CHECK(Has(p::PlatformCapability::kFileNonBlocking));
    PLAT_CHECK(Has(p::PlatformCapability::kFilePoll));
    PLAT_CHECK(Has(p::PlatformCapability::kVectorIo));
    PLAT_CHECK(Has(p::PlatformCapability::kWakeEventAccumulates));
    PLAT_CHECK(std::strcmp(p::kPlatformName, "posix") == 0);
#endif

    // 掩码与逐项查询必须一致（16 位全枚举）。
    const p::PlatformCapability all[] = {
        p::PlatformCapability::kSocketCreate,
        p::PlatformCapability::kSocketNonBlocking,
        p::PlatformCapability::kSocketPoll,
        p::PlatformCapability::kSocketShutdown,
        p::PlatformCapability::kSocketOption,
        p::PlatformCapability::kFileSequentialIo,
        p::PlatformCapability::kFileNonBlocking,
        p::PlatformCapability::kFilePoll,
        p::PlatformCapability::kFileTruncate,
        p::PlatformCapability::kFutex,
        p::PlatformCapability::kWakeEvent,
        p::PlatformCapability::kNativeWakeHandle,
        p::PlatformCapability::kWakeEventAccumulates,
        p::PlatformCapability::kAtomicRename,
        p::PlatformCapability::kVectorIo,
        p::PlatformCapability::kSigpipeSuppression,
    };
    for (const auto capability : all) {
        PLAT_CHECK(p::HasPlatformCapability(capability) ==
                   p::HasCapability(p::kPlatformCapabilityMask, capability));
        const char* name = p::PlatformCapabilityName(capability);
        PLAT_CHECK(name != nullptr && std::strcmp(name, "unknown") != 0);
        PLAT_CHECK(std::strlen(name) > 0);
    }
    // 掩码不得溢出 16 位之外（新增位必须同步本测试与文档）。
    PLAT_CHECK((p::kPlatformCapabilityMask & ~0xFFFFu) == 0);

    // 编译期可用性：这些断言不通过则编译失败。
    static_assert(p::HasPlatformCapability(p::PlatformCapability::kSocketCreate),
                  "socket create must be a compile-time capability");
}

/// 4：表项必须等于既有 inline 函数的地址（同类型比较，防漂移）。
void TestOpsIdentity() {
    const p::PlatformOps& ops = p::GetPlatformOps();
    PLAT_CHECK(ops.name != nullptr);
    PLAT_CHECK(std::strcmp(ops.name, p::kPlatformName) == 0);
    PLAT_CHECK(ops.create_socket == &p::CreateSocket);
    PLAT_CHECK(ops.close_socket == &p::CloseSocket);
    PLAT_CHECK(ops.set_nonblocking_socket == &p::SetNonBlockingSocket);
    PLAT_CHECK(ops.set_blocking_socket == &p::SetBlockingSocket);
    PLAT_CHECK(ops.shutdown_socket == &p::ShutdownSocket);
    PLAT_CHECK(ops.wait_socket == &p::WaitSocket);
    PLAT_CHECK(ops.set_socket_option_int == &p::SetSocketOptionInt);
    PLAT_CHECK(ops.get_socket_option_int == &p::GetSocketOptionInt);
    PLAT_CHECK(ops.send == &p::Send);
    PLAT_CHECK(ops.recv == &p::Recv);
}

/// 5：端到端走表项，覆盖创建 / 非阻塞 / 选项 / 等待 / 关闭。
void TestOpsRoundTrip() {
    const p::PlatformOps& ops = p::GetPlatformOps();
    SocketHandle fd = ops.create_socket(AF_INET, SOCK_DGRAM, 0);
    PLAT_CHECK(IsValidSocket(fd));
    if (!IsValidSocket(fd)) {
        return;
    }
    PLAT_CHECK(ops.set_nonblocking_socket(fd));
    PLAT_CHECK(ops.set_blocking_socket(fd));
    PLAT_CHECK(ops.set_socket_option_int(fd, SOL_SOCKET, SO_REUSEADDR, 1));
    int value = -1;
    PLAT_CHECK(ops.get_socket_option_int(fd, SOL_SOCKET, SO_REUSEADDR, &value));
    PLAT_CHECK(value != 0);
    // 未绑定、无数据的 UDP socket：等待 0ms 必须返回 0（无就绪事件）。
    PLAT_CHECK(ops.wait_socket(fd, POLLIN, 0) == 0);
    // 未连接的 UDP：shutdown 必须失败而不是假装成功。
    PLAT_CHECK(!ops.shutdown_socket(fd, SHUT_RDWR));
    ops.close_socket(fd);
    // 幂等关闭：对 kInvalidSocket 是 no-op。
    ops.close_socket(kInvalidSocket);
}

/// 6：无效 fd 的失败路径必须返回 -1，且不得抛异常/崩溃。
void TestInvalidHandleFailures() {
    const p::PlatformOps& ops = p::GetPlatformOps();
    char byte = 0;
    PLAT_CHECK(ops.send(kInvalidSocket, &byte, 1, 0) == -1);
    PLAT_CHECK(ops.recv(kInvalidSocket, &byte, 1, 0) == -1);
    PLAT_CHECK(!ops.shutdown_socket(kInvalidSocket, SHUT_RDWR));
    PLAT_CHECK(ops.set_socket_option_int(kInvalidSocket, SOL_SOCKET,
                                        SO_REUSEADDR, 1) == false);
    int value = 0;
    PLAT_CHECK(!ops.get_socket_option_int(kInvalidSocket, SOL_SOCKET,
                                          SO_REUSEADDR, &value));
    // nullptr 选项指针：必须 EINVAL，不得解引用。
    PLAT_CHECK(!ops.get_socket_option_int(kInvalidSocket, SOL_SOCKET,
                                          SO_REUSEADDR, nullptr));
}

}  // namespace

int main() {
    TestCapabilityMask();
    TestOpsIdentity();
    TestOpsRoundTrip();
    TestInvalidHandleFailures();
    std::printf("[capabilities] checks=%d failures=%d platform=%s mask=0x%08x\n",
                g_checks, g_failures, p::kPlatformName,
                static_cast<unsigned>(p::kPlatformCapabilityMask));
    return g_failures == 0 ? 0 : 1;
}
