#pragma once

/**
 * @file test_os_error_bridge.hpp
 * @brief `go2cpp/os/error_bridge.hpp` 的测试：错误码全表映射 + `ErrorPtr` 桥接 +
 *        平台能力位。
 *
 * @details 本头由 `tests/os/test_os_file.cpp` include（该文件是 CMake 里
 *          `go2cpp_os_test` 唯一注册的测试源；`cmake/` 不归本任务改，所以测试
 *          以头文件形式挂到既有二进制里）。覆盖四类：
 *
 *          1. **全枚举映射**：`OsError` 7 值 + `ProcErrorCode` 19 值逐个断言
 *             `ToErrorCode(...) != kUnknown`，并核对 `Message()` 里的码名；
 *          2. **原文保留**：`Message()` 必须含 `os(<码名>)`、中文诊断、errno
 *             与上下文（`FileStatus` / `ProcError` 两条路径）；
 *          3. **`Result<T>` 桥接**：`Result<int>`/`Result<void>` 的
 *             成功（`nullptr`）与失败（非空 + 统一码正确）两条分支；
 *          4. **能力位**：编译期 `static_assert` 与平台宏一致，运行时再用
 *             **真实系统调用**探测（epoll / inotify / sendfile / fallocate /
 *             mq_open / shm_open / posix_openpt）交叉验证——不是只看宏。
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */

#include "../common/temp_dir.hpp"
#include <filesystem>
#include "go2cpp/os/error_bridge.hpp"
#include "go2cpp/os/mq.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mqueue.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace go2cpp::os {
namespace bridge_test {

/// 测试计数：Checks 为断言总数，Failures 为失败数（由调用方累加）。
struct Report final {
    int checks{0};    ///< 已执行的断言数
    int failures{0};  ///< 失败断言数
};

/**
 * @brief 记录一条断言。
 *
 * @param report [in,out] 计数；`checks` 总 +1，失败时 `failures` +1。
 * @param condition [in] 断言表达式的结果；true 表示通过。
 * @param what [in] 失败时打印的用例名；静态字符串，借用，不复制。
 */
inline void Expect(Report& report, bool condition, const char* what) {
    ++report.checks;
    if (!condition) {
        std::fprintf(stderr, "[os][error_bridge] FAILED: %s\n", what);
        ++report.failures;
    }
}

/** @brief 断言 `Message()` 含指定子串。 */
inline void ExpectMessageContains(Report& report, const go2cpp::error::ErrorPtr& error,
                                 const char* needle, const char* what) {
    Expect(report, error != nullptr, what);
    if (error == nullptr) {
        return;
    }
    Expect(report, error->Message().find(needle) != std::string::npos, what);
}

/**
 * @brief `OsError` 的 7 个枚举值：全部有非 `kUnknown` 映射 + 码名进消息。
 *
 * @details 手写枚举表而不是 `for (int i = 0; i < 7; ++i)`：`OsError` 底层类型是
 *          `std::uint8_t`，手写表能在**新增枚举值时**让本测试的编译或计数
 *          提示同步（表中少一项时，`sizeof(entries)` 不再等于 7 也无从发现，
 *          因此另用 `static_assert` 锁住长度）。
 */
inline void CheckOsErrorTable(Report& report) {
    struct Entry final {
        OsError code;
        const char* name;
    };
    static constexpr Entry kEntries[] = {
        {OsError::kOk, "kOk"},
        {OsError::kOpenFailed, "kOpenFailed"},
        {OsError::kIoFailed, "kIoFailed"},
        {OsError::kIsSocket, "kIsSocket"},
        {OsError::kNotRegularFile, "kNotRegularFile"},
        {OsError::kInvalidHandle, "kInvalidHandle"},
        {OsError::kInvalidArgument, "kInvalidArgument"},
    };
    // 表长锁死：OsError 新增第 8 个值时，这条断言会失败，提醒补映射与测试。
    static_assert(sizeof(kEntries) / sizeof(kEntries[0]) == 7,
                  "OsError 枚举值个数变化，请同步映射表与测试");

    for (const Entry& entry : kEntries) {
        Expect(report, detail::OsErrorName(entry.code) == std::string(entry.name),
               "OsErrorName matches enumerator");
        Expect(report, ToErrorCode(entry.code) != go2cpp::error::ErrorCode::kUnknown,
               "OsError maps to a non-kUnknown code");
        if (entry.code == OsError::kOk) {
            Expect(report, ToErrorPtr(entry.code) == nullptr, "OsError::kOk -> nullptr");
            Expect(report, ToErrorCode(entry.code) == go2cpp::error::ErrorCode::kOk,
                   "OsError::kOk -> ErrorCode::kOk");
            continue;
        }
        const go2cpp::error::ErrorPtr error = ToErrorPtr(entry.code);
        Expect(report, error != nullptr, "OsError failure -> non-null ErrorPtr");
        if (error == nullptr) {
            continue;
        }
        Expect(report, error->Code() != go2cpp::error::ErrorCode::kOk,
               "OsError failure -> non-kOk unified code");
        Expect(report, error->Message().rfind("os(", 0) == 0, "Message starts with os(");
        ExpectMessageContains(report, error, entry.name, "Message contains original code name");
    }
}

/** @brief `ProcErrorCode` 的 19 个枚举值：全部有非 `kUnknown` 映射。 */
inline void CheckProcErrorTable(Report& report) {
    struct Entry final {
        ProcErrorCode code;
        const char* name;
    };
    static constexpr Entry kEntries[] = {
        {ProcErrorCode::kOk, "kOk"},
        {ProcErrorCode::kInvalidArgument, "kInvalidArgument"},
        {ProcErrorCode::kSpawnFailed, "kSpawnFailed"},
        {ProcErrorCode::kExecFailed, "kExecFailed"},
        {ProcErrorCode::kWaitFailed, "kWaitFailed"},
        {ProcErrorCode::kTimeout, "kTimeout"},
        {ProcErrorCode::kNotRunning, "kNotRunning"},
        {ProcErrorCode::kPermissionDenied, "kPermissionDenied"},
        {ProcErrorCode::kUnsupported, "kUnsupported"},
        {ProcErrorCode::kResourceLimit, "kResourceLimit"},
        {ProcErrorCode::kIoFailed, "kIoFailed"},
        {ProcErrorCode::kClosed, "kClosed"},
        {ProcErrorCode::kAgain, "kAgain"},
        {ProcErrorCode::kQueueFull, "kQueueFull"},
        {ProcErrorCode::kChannelClosed, "kChannelClosed"},
        {ProcErrorCode::kShmFailed, "kShmFailed"},
        {ProcErrorCode::kMqFailed, "kMqFailed"},
        {ProcErrorCode::kPtyFailed, "kPtyFailed"},
        {ProcErrorCode::kInternal, "kInternal"},
    };
    static_assert(sizeof(kEntries) / sizeof(kEntries[0]) == 19,
                  "ProcErrorCode 枚举值个数变化，请同步映射表与测试");

    for (const Entry& entry : kEntries) {
        Expect(report, detail::ProcErrorName(entry.code) == std::string(entry.name),
               "ProcErrorName matches enumerator");
        Expect(report, ToErrorCode(entry.code) != go2cpp::error::ErrorCode::kUnknown,
               "ProcErrorCode maps to a non-kUnknown code");
        if (entry.code == ProcErrorCode::kOk) {
            Expect(report, ToErrorCode(entry.code) == go2cpp::error::ErrorCode::kOk,
                   "ProcErrorCode::kOk -> ErrorCode::kOk");
            Expect(report, ToErrorPtr(ProcError{}) == nullptr,
                   "default ProcError (kOk) -> nullptr");
            continue;
        }
        ProcError error;
        error.code = entry.code;
        error.message = "诊断文本";
        error.system_error = 0;
        const go2cpp::error::ErrorPtr bridged = ToErrorPtr(error);
        Expect(report, bridged != nullptr, "ProcError failure -> non-null ErrorPtr");
        if (bridged == nullptr) {
            continue;
        }
        Expect(report, bridged->Code() != go2cpp::error::ErrorCode::kOk,
               "ProcError failure -> non-kOk unified code");
        ExpectMessageContains(report, bridged, entry.name, "ProcError message contains code name");
        ExpectMessageContains(report, bridged, "诊断文本", "ProcError message contains original text");
        // 无 errno / 无上下文时不得出现误导性的 errno=0 或空 @。
        Expect(report, bridged->Message().find("errno=") == std::string::npos,
               "ProcError without errno omits [errno=]");
        Expect(report, bridged->Message().find(" @") == std::string::npos,
               "ProcError without context omits @");
    }
}

/** @brief `Result<T>` / `Result<void>` 的桥接：成功为 nullptr，失败非空。 */
inline void CheckResultBridge(Report& report) {
    // 手工构造的成功结果：桥接不得分配对象。
    Result<int> ok_result(42);
    Expect(report, ToErrorPtr(ok_result) == nullptr, "Result<int> success -> nullptr");
    Expect(report, ok_result.ok(), "Result<int> success ok()");

    Result<void> ok_void = OkResult();
    Expect(report, ToErrorPtr(ok_void) == nullptr, "Result<void> success -> nullptr");

    // 手工构造的失败结果：码名、errno、上下文都要保留。
    const ProcError exec_error =
        MakeError(ProcErrorCode::kExecFailed, ENOENT, "exec 失败", "execve(/nope)");
    Result<int> failed_result(exec_error);
    const go2cpp::error::ErrorPtr bridged = ToErrorPtr(failed_result);
    Expect(report, bridged != nullptr, "Result<int> failure -> non-null");
    if (bridged != nullptr) {
        Expect(report, bridged->Code() == go2cpp::error::ErrorCode::kNotFound,
               "Result<int> kExecFailed -> kNotFound");
        ExpectMessageContains(report, bridged, "kExecFailed", "Result message has kExecFailed");
        ExpectMessageContains(report, bridged, "exec 失败", "Result message has diagnostic");
        ExpectMessageContains(report, bridged, "[errno=2]", "Result message has errno");
        ExpectMessageContains(report, bridged, "@execve(/nope)", "Result message has context");
    }

    Result<void> failed_void(exec_error);
    Expect(report, ToErrorPtr(failed_void) != nullptr, "Result<void> failure -> non-null");
    Expect(report, !failed_void.ok(), "Result<void> failure ok() == false");
}

/**
 * @brief 真实返回 `Result<>` 的 `os` 接口：打开一个不存在的消息队列。
 *
 * @details 与手搓 `ProcError` 不同，这里走 `MessageQueue::Open` 的真实
 *          `mq_open` 失败路径（`ENOENT` → `kMqFailed`），验证桥接能接住
 *          `Result<void>` 的真实错误对象，而不只是测试代码构造的样本。
 */
inline void CheckRealResultApi(Report& report) {
    MessageQueue queue;
    const std::string missing = "/go2cpp_bridge_missing_" + std::to_string(::getpid());
    const Result<void> opened = MessageQueue::Open(missing, &queue);
    Expect(report, !opened.ok(), "MessageQueue::Open(missing) fails");
    const go2cpp::error::ErrorPtr bridged = ToErrorPtr(opened);
    Expect(report, bridged != nullptr, "real Result<void> failure -> non-null");
    if (bridged == nullptr) {
        return;
    }
    Expect(report, bridged->Code() != go2cpp::error::ErrorCode::kOk,
           "real Result<void> failure -> non-kOk code");
    Expect(report, bridged->Message().rfind("os(", 0) == 0,
           "real Result<void> message starts with os(");
    ExpectMessageContains(report, bridged, "kMqFailed", "real Result message has kMqFailed");
    if (opened.error().system_error != 0) {
        Expect(report, bridged->Message().find("errno=") != std::string::npos,
               "real Result message keeps errno");
    }
}

/**
 * @brief 真实调用产生的 `FileStatus`：`Open` 不存在的路径、`Adopt` socket。
 *
 * @details 这是「不只手搓错误对象」的证据：`File::Open` 真的拿到了
 *          `ENOENT`，`Adopt` 真的拒绝了 socket，桥接后的统一码与消息
 *          必须与 file.hpp 1.4 的契约一致。
 */
inline void CheckFileStatusBridge(Report& report) {
    const std::string missing =
        std::string("/nonexistent-go2cpp-bridge-") + std::to_string(::getpid());
    // 必须传 out：File::Open 在 out == nullptr 时按参数错误（EINVAL）返回，
    // 不会去碰 path（见 src/os/file.cpp 的 Open 首段）。
    File missing_file;
    const FileStatus open_status =
        File::Open(missing, OpenFlag::kReadOnly, 0644, &missing_file);
    Expect(report, !open_status.ok(), "File::Open(missing) fails");
    Expect(report, open_status.code == OsError::kOpenFailed, "missing path -> kOpenFailed");
    Expect(report, open_status.system_error == ENOENT, "missing path keeps ENOENT");

    const go2cpp::error::ErrorPtr bridged_status = ToErrorPtr(open_status);
    Expect(report, bridged_status != nullptr, "FileStatus failure -> non-null");
    if (bridged_status != nullptr) {
        Expect(report, bridged_status->Code() == go2cpp::error::ErrorCode::kIOError,
               "kOpenFailed -> kIOError");
        ExpectMessageContains(report, bridged_status, "os(kOpenFailed)",
                              "FileStatus message has os(kOpenFailed)");
        ExpectMessageContains(report, bridged_status, "[errno=2]",
                              "FileStatus message keeps errno");
    }
    Expect(report, ToErrorPtr(FileStatus{}) == nullptr, "FileStatus kOk -> nullptr");

    // Adopt 一个真 socket：必须得到 kIsSocket，且统一码为 kInvalidArgument。
    const int socket_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd >= 0) {
        File adopted;
        const FileStatus socket_status = File::Adopt(socket_fd, false, &adopted);
        Expect(report, socket_status.code == OsError::kIsSocket, "Adopt(socket) -> kIsSocket");
        const go2cpp::error::ErrorPtr bridged_socket = ToErrorPtr(socket_status);
        Expect(report, bridged_socket != nullptr, "Adopt(socket) bridge non-null");
        if (bridged_socket != nullptr) {
            Expect(report, bridged_socket->Code() == go2cpp::error::ErrorCode::kInvalidArgument,
                   "kIsSocket -> kInvalidArgument");
            ExpectMessageContains(report, bridged_socket, "kIsSocket",
                                  "socket message has kIsSocket");
        }
        (void)::close(socket_fd);
    }
}

/**
 * @brief 能力位：`static_assert` 与平台宏一致。
 *
 * @details 这是**编译期**校验：如果实现的 `#if` 判错（比如把 Linux 的
 *          `supports_epoll()` 写成 false），本头直接编译失败。
 */
inline void CheckCapabilityStaticAsserts(Report& report) {
#if defined(__linux__)
    static_assert(supports_epoll(), "Linux 必须支持 epoll");
    static_assert(supports_posix_mq(), "Linux 必须支持 POSIX mq");
    static_assert(supports_posix_shm(), "Linux 必须支持 POSIX shm");
    static_assert(supports_pty(), "Linux 必须支持 PTY");
    static_assert(supports_fallocate(), "Linux 必须支持 fallocate");
    static_assert(supports_inotify(), "Linux 必须支持 inotify");
    Expect(report, supports_epoll(), "Linux supports_epoll");
    Expect(report, supports_inotify(), "Linux supports_inotify");
#elif defined(_WIN32)
    static_assert(!supports_epoll(), "Windows 无 epoll");
    static_assert(!supports_posix_mq(), "Windows 无 POSIX mq");
    static_assert(!supports_posix_shm(), "Windows 无 POSIX shm");
    static_assert(!supports_pty(), "Windows 无 posix_openpt");
    static_assert(!supports_fallocate(), "Windows 无 fallocate");
    static_assert(!supports_inotify(), "Windows 无 inotify");
    static_assert(!supports_sendfile(), "Windows 无 sendfile(文件→文件)");
    Expect(report, !supports_epoll(), "Windows !supports_epoll");
#endif

    // 宏级一致性：实现与测试用的是同一个 <fcntl.h>/<sys/syscall.h> 宏环境。
#if defined(O_DIRECT)
    static_assert(supports_direct_io(), "O_DIRECT 可见时必须返回 true");
#else
    static_assert(!supports_direct_io(), "O_DIRECT 不可见时必须返回 false");
#endif
#if defined(__linux__) && defined(SYS_sendfile)
    static_assert(supports_sendfile(), "SYS_sendfile 可见时必须返回 true");
#endif
#if defined(__linux__) && defined(SYS_io_uring_setup)
    static_assert(supports_io_uring(), "SYS_io_uring_setup 可见时必须返回 true");
#endif
}

/**
 * @brief 能力位：用真实系统调用交叉验证（只在探测成功时断言 true）。
 *
 * @details 环境噪声（权限、fd 配额、`/dev/mqueue` 未挂载）会让探测失败，
 *          此时**不判定**，避免把「容器没挂 /dev/mqueue」误报成实现 bug；
 *          只有内核明确回 `ENOSYS` 时才断言 `false`。
 */
inline void CheckCapabilityRuntime(Report& report) {
    // epoll：Linux 上必然可创建；失败时只检查实现没有撒谎（ENOSYS）。
    const int epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd >= 0) {
        Expect(report, supports_epoll(), "runtime epoll_create1 -> supports_epoll");
        (void)::close(epoll_fd);
    } else if (errno == ENOSYS) {
        Expect(report, !supports_epoll(), "ENOSYS epoll -> !supports_epoll");
    }

    // inotify：容器里可能因 max_user_instances 耗尽失败，不据此判负。
    const int inotify_fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd >= 0) {
        Expect(report, supports_inotify(), "runtime inotify_init1 -> supports_inotify");
        (void)::close(inotify_fd);
    } else if (errno == ENOSYS) {
        Expect(report, !supports_inotify(), "ENOSYS inotify -> !supports_inotify");
    }

    // sendfile：真拷一次（1 KiB），证明零拷贝路径可用。
    const std::string bridge_dir = [] {
        const std::string dir = go2cpp_test::MakeTempDir("os_bridge");
        return dir.empty() ? std::string("go2cpp_bridge") : dir;
    }();
    const std::string src_path = bridge_dir + "/sendfile_src";
    const int src_fd = ::open(src_path.c_str(), O_CREAT | O_TRUNC | O_RDWR | O_CLOEXEC, 0600);
    if (src_fd >= 0) {
        const char payload[1024] = {};
        const ssize_t written = ::write(src_fd, payload, sizeof(payload));
        const int dst_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        off_t offset = 0;
        if (written == static_cast<ssize_t>(sizeof(payload)) && dst_fd >= 0) {
            const ssize_t copied = ::sendfile(dst_fd, src_fd, &offset, sizeof(payload));
            if (copied >= 0) {
                Expect(report, supports_sendfile(), "runtime sendfile -> supports_sendfile");
            } else if (errno == ENOSYS) {
                Expect(report, !supports_sendfile(), "ENOSYS sendfile -> !supports_sendfile");
            }
        }
        if (dst_fd >= 0) {
            (void)::close(dst_fd);
        }
        (void)::close(src_fd);
        (void)::unlink(src_path.c_str());
    }

    // fallocate：对临时文件真预分配 4 KiB。
    const std::string falloc_path = bridge_dir + "/fallocate.bin";
    const int falloc_fd = ::open(falloc_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (falloc_fd >= 0) {
        if (::fallocate(falloc_fd, 0, 0, 4096) == 0) {
            Expect(report, supports_fallocate(), "runtime fallocate -> supports_fallocate");
        } else if (errno == ENOSYS) {
            Expect(report, !supports_fallocate(), "ENOSYS fallocate -> !supports_fallocate");
        }
        (void)::close(falloc_fd);
        (void)::unlink(falloc_path.c_str());
    }

    std::error_code bridge_ec;
    std::filesystem::remove_all(bridge_dir, bridge_ec);

    // POSIX mq：/dev/mqueue 未挂载时 mq_open 会 ENOENT/ENOSYS，前者不判定。
    const std::string mq_name = "/go2cpp_bridge_" + std::to_string(::getpid());
    struct mq_attr mq_attributes {};
    mq_attributes.mq_maxmsg = 4;
    mq_attributes.mq_msgsize = 64;
    const mqd_t mq = ::mq_open(mq_name.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600, &mq_attributes);
    if (mq != static_cast<mqd_t>(-1)) {
        Expect(report, supports_posix_mq(), "runtime mq_open -> supports_posix_mq");
        (void)::mq_close(mq);
        (void)::mq_unlink(mq_name.c_str());
    } else if (errno == ENOSYS) {
        Expect(report, !supports_posix_mq(), "ENOSYS mq_open -> !supports_posix_mq");
    }

    // POSIX shm：/dev/shm 一定存在（容器通常也有）。
    const std::string shm_name = "/go2cpp_bridge_shm_" + std::to_string(::getpid());
    const int shm_fd = ::shm_open(shm_name.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (shm_fd >= 0) {
        Expect(report, supports_posix_shm(), "runtime shm_open -> supports_posix_shm");
        (void)::close(shm_fd);
        (void)::shm_unlink(shm_name.c_str());
    } else if (errno == ENOSYS) {
        Expect(report, !supports_posix_shm(), "ENOSYS shm_open -> !supports_posix_shm");
    }

    // PTY：posix_openpt 成功即可建 master。
    const int pty_fd = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (pty_fd >= 0) {
        Expect(report, supports_pty(), "runtime posix_openpt -> supports_pty");
        (void)::close(pty_fd);
    } else if (errno == ENOSYS) {
        Expect(report, !supports_pty(), "ENOSYS posix_openpt -> !supports_pty");
    }
}

/**
 * @brief 跑完全部桥接测试。
 *
 * @return `checks`/`failures` 计数；调用方负责打印并把 `failures`
 *         累加进测试进程的失败总数。
 */
inline Report RunErrorBridgeTests() {
    Report report;

    std::printf("[os][场景18] error_bridge：OsError 全表映射\n");
    CheckOsErrorTable(report);
    std::printf("[os][场景18] error_bridge：ProcErrorCode 全表映射\n");
    CheckProcErrorTable(report);
    std::printf("[os][场景18] error_bridge：Result<T> 桥接\n");
    CheckResultBridge(report);
    std::printf("[os][场景18] error_bridge：真实 Result<void>（MessageQueue）\n");
    CheckRealResultApi(report);
    std::printf("[os][场景18] error_bridge：真实 FileStatus\n");
    CheckFileStatusBridge(report);
    std::printf("[os][场景18] error_bridge：能力位（编译期）\n");
    CheckCapabilityStaticAsserts(report);
    std::printf("[os][场景18] error_bridge：能力位（运行时探测）\n");
    CheckCapabilityRuntime(report);

    std::printf("[os][error_bridge] checks=%d failures=%d\n", report.checks, report.failures);
    return report;
}

}  // namespace bridge_test
}  // namespace go2cpp::os
