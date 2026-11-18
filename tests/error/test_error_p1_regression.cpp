// tests/error/test_error_p1_regression.cpp
// 目的：回归大任务 4 的 P1/P2 修复（见 docs/reports/t3/module/error.md C-01/C-04）：
//   1. 错误码转换边界：FromPosixErrno / FromWinSockError / FromWin32Error
//      对负数、超界、INT_MAX/INT_MIN 必须返回 kUnknown，不允许有符号溢出，
//      也不允许非法值落进相邻码段（负值曾被映射到 [-8000, 2000) 区间）。
//   2. 静态析构期使用哨兵：DestroyTable() / CurrentErrorSlot() 采用故意泄漏
//      的堆对象；全局对象析构与 atexit 回调都在哨兵静态局部析构之后执行，
//      此时仍必须能读写当前错误、迭代释放深链（5000 层）。
//
// 纯 header-only，C++17，-Wall -Wextra -Wpedantic -Werror 零警告。
#include "go2cpp/error.hpp"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (condition) {
        return;
    }
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expression);
    ++g_failures;
}

#define CHECK(condition) Check((condition), #condition, __FILE__, __LINE__)

using go2cpp::error::ClearCurrentError;
using go2cpp::error::CurrentError;
using go2cpp::error::ErrorCategory;
using go2cpp::error::ErrorCategoryOf;
using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorPtr;
using go2cpp::error::FromPosixErrno;
using go2cpp::error::FromWin32Error;
using go2cpp::error::FromWinSockError;
using go2cpp::error::Join;
using go2cpp::error::NewError;
using go2cpp::error::SetCurrentError;
using go2cpp::error::ToPosixErrno;
using go2cpp::error::ToWin32Error;
using go2cpp::error::ToWinSockError;
using go2cpp::error::Wrap;

constexpr int AsInt(ErrorCode code) noexcept { return static_cast<int>(code); }

// ---------------------------------------------------------------------------
// 1. 错误码转换边界
// ---------------------------------------------------------------------------

void TestPosixErrnoBoundaries() {
    // 合法区间的两端与常见值：行为必须与旧实现逐值一致。
    CHECK(AsInt(FromPosixErrno(1)) == 1001);
    CHECK(AsInt(FromPosixErrno(133)) == 1133);
    CHECK(AsInt(FromPosixErrno(200)) == 1200);
    for (int value = 1; value <= 200; ++value) {
        const ErrorCode code = FromPosixErrno(value);
        CHECK(ToPosixErrno(code) == value);
        CHECK(AsInt(code) > 1000);
        CHECK(AsInt(code) <= 1200);
    }
    // 非法输入：0/负数/超上界/INT 极值一律 kUnknown，不参与任何段的反查。
    const int invalid[] = {-100000, -1, 0, 201, 1000, 65536, INT_MAX, INT_MIN};
    for (const int value : invalid) {
        const ErrorCode code = FromPosixErrno(value);
        CHECK(code == ErrorCode::kUnknown);
        CHECK(ToPosixErrno(code) == 0);
        CHECK(ToWinSockError(code) == 0);
        CHECK(ToWin32Error(code) == 0);
    }
}

void TestWinSockBoundaries() {
    // WSA 实测值域 10004–11004；两端都落在 Winsock 段 (2000, 3004]。
    CHECK(AsInt(FromWinSockError(10004)) == 2004);
    CHECK(AsInt(FromWinSockError(11004)) == 3004);
    CHECK(ToWinSockError(FromWinSockError(10060)) == 10060);
    for (int value = 10004; value <= 11004; ++value) {
        const ErrorCode code = FromWinSockError(value);
        CHECK(AsInt(code) > 2000);
        CHECK(AsInt(code) <= 3004);
        CHECK(ToWinSockError(code) == value);
    }
    // 旧实现：0 -> -8000（负值），10000 -> 2000（段外且反查丢失），
    // 11005 -> 3005（落进 Win32 段）。修复后全部 kUnknown。
    const int invalid[] = {-100000, -1, 0, 9999, 10000, 10001, 10003,
                           11005, 65536, INT_MAX, INT_MIN};
    for (const int value : invalid) {
        CHECK(FromWinSockError(value) == ErrorCode::kUnknown);
    }
}

void TestWin32Boundaries() {
    // 0 = ERROR_SUCCESS 映射到段基址 4000，反查仍为 0；2250 是段上界。
    CHECK(AsInt(FromWin32Error(0)) == 4000);
    CHECK(AsInt(FromWin32Error(2)) == 4002);
    CHECK(ToWin32Error(FromWin32Error(2)) == 2);
    CHECK(AsInt(FromWin32Error(2250)) == 6250);
    CHECK(ToWin32Error(FromWin32Error(2250)) == 2250);
    for (int value = 0; value <= 2250; ++value) {
        const ErrorCode code = FromWin32Error(value);
        CHECK(AsInt(code) >= 4000);
        CHECK(AsInt(code) <= 6250);
        CHECK(ToWin32Error(code) == value);
    }
    // 旧实现：INT_MAX 触发有符号加法溢出（UB）；-1 -> 3999（撞进 POSIX 段
    // 与 Winsock 段之间）；2251 -> 6251（段外）。
    const int invalid[] = {-100000, -1, 2251, 10000, 65536, INT_MAX, INT_MIN};
    for (const int value : invalid) {
        CHECK(FromWin32Error(value) == ErrorCode::kUnknown);
    }
}

void TestInvalidCodesDoNotLeakIntoOtherSegments() {
    // 非法输入产生的码必须是显式的 kUnknown，而不是「恰好」落在某段里的值。
    for (const int value : {-100000, -1, 2251, 10000, 65536, INT_MAX, INT_MIN}) {
        const ErrorCode code = FromWin32Error(value);
        CHECK(code == ErrorCode::kUnknown);
        CHECK(ToPosixErrno(code) == 0);
        CHECK(ToWinSockError(code) == 0);
        CHECK(ToWin32Error(code) == 0);
        CHECK(ErrorCategoryOf(code) == ErrorCategory::kUnknown);
        CHECK(ErrorCodeName(code) == std::string_view("UNKNOWN"));
    }
    for (const int value : {-100000, -1, 0, 9999, 11005, INT_MAX, INT_MIN}) {
        const ErrorCode code = FromWinSockError(value);
        CHECK(code == ErrorCode::kUnknown);
        CHECK(ToPosixErrno(code) == 0);
        CHECK(ToWin32Error(code) == 0);
        CHECK(ErrorCategoryOf(code) == ErrorCategory::kUnknown);
    }
}

// ---------------------------------------------------------------------------
// 2. 静态析构期使用哨兵
// ---------------------------------------------------------------------------

#if defined(__linux__)
/// @brief 地址是否属于某个已加载的可执行映像/DSO。
/// @details 故意泄漏的哨兵在堆上（dladdr 解析不到）；回退成函数局部
///          `static` 时会落回测试可执行文件的 .bss，dladdr 可解析到文件名。
bool IsInLoadedImage(const void* address) {
    Dl_info info{};
    if (::dladdr(const_cast<void*>(address), &info) == 0) {
        return false;
    }
    return info.dli_fname != nullptr && info.dli_fname[0] != '\0';
}
#endif

[[noreturn]] void FailStaticTeardown(const char* phase, const char* what) {
    std::fprintf(stderr, "[%s] static-teardown probe FAILED: %s\n", phase, what);
    std::abort();
}

/**
 * @brief 在「哨兵静态局部已析构」的时序下使用哨兵。
 *
 * @param phase [in] 触发阶段标签（`atexit` / `global-dtor`），仅用于日志。
 *
 * @details 两个调用点都晚于 `DestroyTable()`/`CurrentErrorSlot()` 的静态局部
 *          析构（后构造先析构）：
 *          - `atexit` 回调在 main 第一行注册，早于哨兵首次构造；
 *          - 全局对象在 main 之前构造，晚于哨兵析构。
 *          修复版哨兵是堆上故意泄漏对象，因此这里读写仍然有效；回退成
 *          函数局部 `static` 时地址会回到可执行映像，直接判定失败。
 */
void ProbeSentinelDuringStaticTeardown(const char* phase) {
    // step1: 哨兵对象本身必须仍处于生命周期内（堆上，不在可执行映像里）。
    auto* const slot = &go2cpp::error::CurrentErrorSlot();
    auto* const table = &go2cpp::error::detail::DestroyTable();
    if (slot->SlotId() == 0 || table->SlotId() == 0) {
        FailStaticTeardown(phase, "sentinel slot id is 0");
    }
#if defined(__linux__)
    if (IsInLoadedImage(slot)) {
        FailStaticTeardown(
            phase, "CurrentErrorSlot sentinel lives in the executable image "
                   "(static-local regression)");
    }
    if (IsInLoadedImage(table)) {
        FailStaticTeardown(
            phase, "DestroyTable sentinel lives in the executable image "
                   "(static-local regression)");
    }
#endif

    // step2: 最近错误槽的写入/读取/清除必须完整可用。
    SetCurrentError(NewError("static-teardown", ErrorCode::kInternal));
    const ErrorPtr current = CurrentError();
    if (!current || current->Message() != "static-teardown") {
        FailStaticTeardown(phase, "SetCurrentError/CurrentError round-trip failed");
    }
    ClearCurrentError();
    if (CurrentError()) {
        FailStaticTeardown(phase, "ClearCurrentError left a value");
    }

    // step3: 迭代释放 5000 层 Join 链（EnqueueDestroyAll 路径）。
    ErrorPtr node = NewError("leaf");
    for (int depth = 0; depth < 5000; ++depth) {
        node = Join({node});
    }
    node.reset();

    // step4: 迭代释放 5000 层 Wrapped 链（EnqueueDestroy 路径）。
    ErrorPtr wrapped = NewError("root");
    for (int depth = 0; depth < 5000; ++depth) {
        wrapped = Wrap(std::move(wrapped), "layer");
    }
    wrapped.reset();

    // step5: 清掉本次在已结束的线程存储外壳里创建的工作表值，避免
    //        静态析构期分配在 LeakSanitizer 下被误报。
    go2cpp::error::detail::DestroyTable().Reset();
    go2cpp::error::CurrentErrorSlot().Reset();

    std::fprintf(stderr, "[%s] static-teardown probe ok\n", phase);
}

void OnExit() {
    // atexit 回调不能抛异常：任何异常都按失败处理（abort 让 ctest 看到非零）。
    try {
        ProbeSentinelDuringStaticTeardown("atexit");
    } catch (...) {
        std::fprintf(stderr, "[atexit] unexpected exception during teardown probe\n");
        std::abort();
    }
}

/// @brief main 之前构造、main 之后析构的探针（最坏的静态析构时序）。
struct StaticTeardownProbe {
    ~StaticTeardownProbe() {
        try {
            ProbeSentinelDuringStaticTeardown("global-dtor");
        } catch (...) {
            std::fprintf(stderr, "[global-dtor] unexpected exception during teardown probe\n");
            std::abort();
        }
    }
};

StaticTeardownProbe g_static_teardown_probe;

void TestSentinelDuringNormalExecution() {
    // 预热：让哨兵的静态局部在 main 内构造，这样退出阶段才会「先析构
    // 哨兵、后析构全局对象」——正是 C-01 描述的时序。
    CHECK(go2cpp::error::detail::DestroyTable().SlotId() != 0);
    CHECK(go2cpp::error::CurrentErrorSlot().SlotId() != 0);
    SetCurrentError(NewError("warmup", ErrorCode::kInternal));
    CHECK(CurrentError() != nullptr);
    CHECK(CurrentError()->Message() == "warmup");
    ClearCurrentError();
    CHECK(CurrentError() == nullptr);

    ErrorPtr node = NewError("leaf");
    for (int depth = 0; depth < 5000; ++depth) {
        node = Join({node});
    }
    node.reset();
    CHECK(true);
}

}  // namespace

int main() {
    // 必须在任何错误 API 之前注册：保证回调晚于哨兵的静态局部析构执行。
    if (std::atexit(OnExit) != 0) {
        std::fprintf(stderr, "std::atexit registration failed\n");
        return EXIT_FAILURE;
    }

    TestPosixErrnoBoundaries();
    TestWinSockBoundaries();
    TestWin32Boundaries();
    TestInvalidCodesDoNotLeakIntoOtherSegments();
    TestSentinelDuringNormalExecution();

    if (g_failures != 0) {
        std::fprintf(stderr, "error_p1_regression: %d failure(s) in %d checks\n",
                     g_failures, g_checks);
        return EXIT_FAILURE;
    }
    std::printf("error_p1_regression: all %d checks passed\n", g_checks);
    return EXIT_SUCCESS;
}
