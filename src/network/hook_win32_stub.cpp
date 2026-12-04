/**
 * @file hook_win32_stub.cpp
 * @brief Windows 上的 hook 空实现（**能力降级，非功能等价**）。
 *
 * ## 为什么需要这个文件
 * Go2Cpp 的 hook 层依赖 `LD_PRELOAD` + `dlsym(RTLD_NEXT)` 拦截 libc 调用，
 * **Windows 没有等价机制**（最接近的 API hooking 需要每进程注入 + trampoline，
 * 工程量和稳定性都不可接受）。
 *
 * Go 的 goroutine 是**编译器插桩**（`morestack` + 抢占点），不需要 hook；
 * Go2Cpp 用 hook 在用户层模拟——**Windows 上这条路走不通**。
 *
 * ## 所以 Windows 上
 * - `enabled()` **恒 false**（永不接管）；`set_enabled()` 是空操作；
 * - 所有系统调用**直通**（无 park、无 fiber 化），`Socket::recv/send` 真正阻塞线程；
 * - `OpEnabled()` 恒 false —— 每函数开关（`hook.enable_*`）不生效；
 * - `error_counters()` 全 0；`connect_timeout()` 恒 0（无 hook 超时语义）；
 * - `mark_system_nonblocking()` / `bind_io_manager()` 空操作。
 *
 * 结论：**依赖 hook 的「同步代码自动并发」在 Windows 上不生效**；GMP 连接层
 * （Scheduler + hook）必须回退 bento 线程池（douyin 的 `--bento` /
 * `DOUYIN_BENTO=1`，以及 `DOUYIN_HAVE_GMP_HTTP` 缺失时的自动回退分支）。
 *
 * ## 符号覆盖
 * 覆盖 `include/go2cpp/network/hook.hpp` 里除 `*_f` 原始调用 API 之外的**全部**
 * 公开符号（含 C ABI 三个）。`*_f` 在 Windows 上刻意**不导出**：它们承诺
 * 「libc 原始行为」，而 Winsock 下 `read/write` 与 `recv/send` 并不等价，
 * 空桩会把「未实现」伪装成「直通」。仓库内没有任何 Windows TU 引用它们
 * （`cmake/Go2CppTests.cmake:1638` 把 io_hook_* 示例排除在 Windows 之外）。
 *
 * 详见 `docs/plans/cross-platform-plan.md` §1.3（hook 是 TOP1 风险）与
 * `docs/reports/cross-platform-syscall-audit.md`（硬阻断 1）。
 */
#if !defined(__linux__)

#include "go2cpp/network/hook.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace go2cpp::hook {

void set_enabled(bool /*enabled*/) noexcept {}
bool enabled() noexcept { return false; }

void bind_io_manager(IOManager* /*manager*/) noexcept {}
IOManager* bound_io_manager() noexcept { return nullptr; }

void mark_system_nonblocking(SocketHandle /*fd*/) noexcept {}

void set_connect_timeout(std::chrono::milliseconds /*timeout*/) noexcept {}
std::chrono::milliseconds connect_timeout() noexcept {
    return std::chrono::milliseconds(0);
}

bool ShouldRetryAfterEintr(int /*retries_used*/) noexcept { return false; }

HookErrorCounters error_counters() noexcept { return HookErrorCounters{}; }
void reset_error_counters() noexcept {}

const char* ToString(HookOp /*op*/) noexcept { return "unknown"; }

bool OpFromString(const std::string& /*name*/, HookOp* /*out*/) noexcept {
    // Windows 上所有 op 都不可控；不写 out（调用方看到 false 就不该读它）。
    return false;
}

bool OpEnabled(HookOp /*op*/) noexcept { return false; }
bool SetOpEnabled(HookOp /*op*/, bool /*enabled*/) noexcept { return false; }
void SetAllOpsEnabled(bool /*enabled*/) noexcept {}
std::uint32_t OpMask() noexcept { return 0; }

// 配置注册是「把 hook.enable_* 绑到位图」；Windows 上位图恒 0、不接受修改，
// 注册没有意义，保持空实现（调用方拿到的是 no-op，不会误以为开关可用）。
void RegisterHookConfig(::go2cpp::config::Config& /*config*/) {}

ScopedEnable::ScopedEnable() noexcept {}
ScopedEnable::~ScopedEnable() {}
ScopedEnable::ScopedEnable(ScopedEnable&& other) noexcept
    : m_active(other.m_active) {
    other.m_active = false;
}

ScopedIOManagerBinding::ScopedIOManagerBinding(IOManager* /*manager*/) noexcept
    : m_previous(nullptr) {}

ScopedIOManagerBinding::~ScopedIOManagerBinding() {}

}  // namespace go2cpp::hook

// 宿主（preload 场景 / 外部进程）用的 C ABI：Windows 上全部是 no-op，
// `go2cpp_hook_is_enabled()` 恒返回 0 —— 探测方据此判定「无 hook 能力」。
extern "C" {

void go2cpp_hook_set_enabled(int /*enabled*/) noexcept {}
int go2cpp_hook_is_enabled() noexcept { return 0; }
void go2cpp_hook_bind_io_manager(void* /*manager*/) noexcept {}

}  // extern "C"

#endif  // !defined(__linux__)
