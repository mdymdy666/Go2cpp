// ===========================================================================
// Windows 实现：进程子层（设计性不支持，全符号 + 显式失败）
// ===========================================================================
//
// ## 为什么 Windows 上不支持
//
// `proc` 子层的**契约**建立在 POSIX 进程模型上，逐项都没有 Windows 等价物：
//
// | 契约 | POSIX 实现 | Windows 现状 |
// |---|---|---|
// | 启动 | `fork` + `execve` + CLOEXEC 错误管道回传 exec 的 errno | `CreateProcessW` 起进程，但无 fork 语义、无 exec 失败归因 |
// | 等待 | `wait4`（WIFEXITED/WIFSIGNALED/WCOREDUMP） | `WaitForSingleObject` + `GetExitCodeProcess`，无 core dump/停止态 |
// | 信号 | `kill`/`killpg`，TERM→KILL 阶梯 | 无进程组信号；`TerminateProcess` 不可被捕获，不是 SIGKILL 等价物 |
// | 状态 | `/proc/<pid>/stat`（RSS/CPU/线程/启动时刻） | 需 `GetProcessMemoryInfo`/`NtQuerySystemInformation`，字段与权限模型不同 |
// | 限权 | `setpriority`/`sched_*`/`setrlimit`/`prlimit64`/`oom_score_adj`/uid/gid | 无 uid/gid/rlimit/nice/oom 语义 |
//
// 因此本模块在 Windows 上是**全符号 + 显式失败**：每个依赖上述能力的入口都返回
// `kUnsupported + ENOSYS`，并把「为什么」写进 `ProcError::message`。绝不返回
// 「看起来成功」的结果，也绝不返回 `nullptr` 后端（解引用空指针比明确错误更难查）。
//
// 唯一例外是**纯内存逻辑**（`ToString` 表、`SignalName`、`ExitStatus::ToString`、
// `ProcError::ToString`、统计快照、`MakeRealClock`、`LoadProcessDefaults`）。
// 它们不碰任何系统调用，两个平台语义相同；若也做成「失败」，调用方连诊断信息
// 都拿不到。这部分从 `src/os/proc.cpp` **逐字复制**，理由与对应关系写在每个函数
// 上方。**修改任何一处必须同步另一处**。
//
// ## 调用方应该怎么做
//
// 1. 需要「在 Windows 上跑子进程并收集输出」：直接用 `CreateProcessW` + 自己的
//    管道泵，或 `_spawnvp`/`_popen`；本模块**不提供**跨平台进程抽象。
// 2. 需要判断平台能力：用编译期 `#if defined(_WIN32)`，**不要**运行时探测——本
//    模块没有能力位，任何探测都会得到 `kUnsupported`。
// 3. 跨平台调用方必须把 `kUnsupported` 当作**编译期就知道**的分支，不要重试。
// 4. 只需要日志/统计/时钟：这些在 Windows 上**可用**，可正常调用。
//
// ## 本文件负责的公开符号（计数基线）
//
// `include/go2cpp/os/proc.hpp` 的非 inline 公开符号共 **53** 个：
//   - 本文件定义 **50** 个（见下方各分组）；
//   - `src/os/proc.cpp` 的 `_WIN32` 分支定义 **3** 个
//     （`MakeError` / `MakeErrnoError` / `DefaultProcessBackend`）。
//
// ## 历史（为什么这里没有 CreateProcessW 实现）
//
// 上一版本文件搬出过一段 `CreateProcessW` 的 `RealBackend::Spawn`（原 `proc.cpp`
// 函数体内的死代码），但它**从未接线**：`DefaultProcessBackend()` 返回的是
// `UnsupportedBackend`，且 `Wait`/`Kill`/`Query`/`Alive` 都没有实现。保留它只会
// 让维护者以为「Windows 能起进程」，而实际调用链永远走不到；即使强行接线，
// 也会得到「能起进程、不能等/杀」的半成品——`Process` 析构时 `Kill` 失败，
// 子进程**泄漏**。因此本次删除该段死代码，改为统一的显式失败。
// 需要恢复时：`git show 9817a34:src/os/proc_win.cpp`（注意其中的
// `QuoteArg` 反斜杠转义缺陷与 `Wait`/`Kill` 缺失，接线前必须一并修）。
#if defined(_WIN32)

#include "go2cpp/os/proc.hpp"

#include "go2cpp/os/channel.hpp"

#include "go2cpp/config/config.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <io.h>  // _close：拒绝接管时回收注入后端交回的父侧 fd
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace go2cpp::os {

namespace {

/// Windows 上所有「能力缺失」统一带 `ENOSYS`：调用方据此区分「平台没有」与「参数错」。
constexpr int kNotSupported = ENOSYS;

/**
 * @brief 构造一条「Windows 上不支持」的错误。
 *
 * @param what [in] 出错入口名（如 `Process::Wait`）——同时用作 `context`，
 *        让日志能直接定位到调用点；**不可为 nullptr**。
 * @return `kUnsupported + ENOSYS` 的 `ProcError`；`message` 非空且带文档指引。
 *
 * ## 定位
 * 本文件**唯一**的错误构造点。所有显式失败入口都必须经过它，保证错误域一致
 * （测试断言 `code==kUnsupported && system_error==ENOSYS && !message.empty()`）。
 * 绕过它手写 `MakeError` 会让「哪些入口是平台缺失」变得不可枚举。
 */
ProcError Unsupported(const char* what) {
    return MakeError(ProcErrorCode::kUnsupported, kNotSupported,
                     std::string(what) +
                         ": Windows 上未实现（依赖 POSIX 进程/信号/procfs 语义；"
                         "见 important_docs/platform_diff/WindowsCantDo/ 与 "
                         "docs/reports/cross-platform-syscall-audit.md）",
                     std::string("os::") + what);
}

// ---------------------------------------------------------------------------
// 全局状态（统计 + 事件/行 sink）
//
// 与 `src/os/proc.cpp` 的 `GlobalState`/`State()` 保持同构：Windows 上没有任何
// 入口会累加计数，但 `StatsSnapshot`/`ResetStats`/`SetEventSink` 等仍必须可调用
// （纯内存，调用方可能用来初始化/清理观测设施）。
// ---------------------------------------------------------------------------

struct GlobalState final {
    std::atomic<std::uint64_t> spawned{0};
    std::atomic<std::uint64_t> spawn_failed{0};
    std::atomic<std::uint64_t> exited{0};
    std::atomic<std::uint64_t> signaled{0};
    std::atomic<std::uint64_t> timed_out{0};
    std::atomic<std::uint64_t> killed{0};
    std::atomic<std::uint64_t> conditions{0};
    std::atomic<std::uint64_t> reaped{0};
    std::atomic<std::uint64_t> live{0};
    std::atomic<bool> default_logging{false};

    std::mutex sink_mutex;
    ProcEventSink event_sink;
    StderrLineSink stderr_sink;
};

GlobalState& State() {
    static GlobalState state;
    return state;
}

/**
 * @brief 同步派发一条事件到当前 sink（异常隔离）。
 *
 * @param event [in] 事件；生命周期仅在调用期间，sink 不得保存引用。
 *
 * ## 定位
 * 观测是**扩展点**，不是主流程：sink 抛异常必须被吞掉，否则一个坏的回调会把
 * 进程操作带崩。Windows 上 `Spawn` 失败也会派发 `kSpawnFailed`，让依赖事件的
 * 上层能看到失败原因（与 Linux 失败路径同构）。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；取 sink 时持锁，**调用 sink 时不持锁**（避免重入死锁）。
 * - 失败语义：`noexcept` 语义（吞掉一切异常）；不改变任何状态。
 * - 不变量：返回后 sink 已被完整执行或异常被吞。
 */
void EmitEvent(const ProcEvent& event) {
    ProcEventSink sink;
    {
        std::lock_guard<std::mutex> lock(State().sink_mutex);
        sink = State().event_sink;
    }
    if (!sink) {
        return;
    }
    try {
        sink(event);
    } catch (...) {
        // 观测是扩展点：一个坏 sink 不能把进程操作带崩。
    }
}

/// 默认事件日志：把事件写到 stderr。
///
/// @note Linux 版走 `go2cpp::logging`（`GO2CPP_LOG_INFO`）；Windows 这里用
///       `std::fprintf` 直接写 stderr，**语义同为「写到 stderr」**，但少一条
///       `go2cpp_log` 链接依赖。日志格式不是本模块的契约，无人据此断言。
void DefaultEventLog(const ProcEvent& event) {
    std::fprintf(stderr, "os.proc event=%s pid=%d pgid=%d exit=%d signal=%d reason=%s\n",
                 ToString(event.type), static_cast<int>(event.pid),
                 static_cast<int>(event.pgid), event.exit_code, event.signal,
                 event.reason.c_str());
}

/// 默认 stderr 行日志（同上：直接写 stderr）。
void DefaultStderrLog(const StderrLine& line) {
    std::fprintf(stderr, "os.proc stderr pid=%d pgid=%d] %s%s\n",
                 static_cast<int>(line.pid), static_cast<int>(line.pgid),
                 line.text.c_str(), line.partial ? " <partial>" : "");
}

// ---------------------------------------------------------------------------
// 配置读取（与 `src/os/proc.cpp` 的 `Read*Config` 同构，逐字复制）
// ---------------------------------------------------------------------------

int ReadIntConfig(const char* name, int fallback) {
    auto variable = go2cpp::config::Config::Instance().Lookup<int>(name, fallback, "");
    return variable ? variable->GetValue() : fallback;
}

bool ReadBoolConfig(const char* name, bool fallback) {
    auto variable = go2cpp::config::Config::Instance().Lookup<bool>(name, fallback, "");
    return variable ? variable->GetValue() : fallback;
}

std::string ReadStringConfig(const char* name, const char* fallback) {
    auto variable =
        go2cpp::config::Config::Instance().Lookup<std::string>(name, fallback, "");
    return variable ? variable->GetValue() : std::string(fallback);
}

std::uint64_t ReadUInt64Config(const char* name, std::uint64_t fallback) {
    auto variable = go2cpp::config::Config::Instance().Lookup<std::int64_t>(
        name, static_cast<std::int64_t>(fallback), "");
    if (!variable) {
        return fallback;
    }
    const std::int64_t value = variable->GetValue();
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}

// ---------------------------------------------------------------------------
// 已关闭的通道（`Process::channel()` 在无通道时的返回值）
//
// 接口按引用返回，不能返回空引用，因此必须有一个**真实的**已关闭对象。
// Linux 版用 `FdChannel(-1, false); Close();`；Windows 上 `FdChannel` 的构造虽
// 可用（它是显式失败实现），但为了让 `proc` 不依赖 `channel` 的具体后端，这里
// 直接给一个最小的 `MessageChannel` 子类——语义相同：`closed()==true`、
// 读/写都返回 `kClosed`。
// ---------------------------------------------------------------------------

class ClosedChannelImpl final : public MessageChannel {
public:
    ClosedChannelImpl() = default;

    Result<void> Write(ByteSpan /*data*/, std::chrono::milliseconds /*timeout*/) override {
        return MakeError(ProcErrorCode::kClosed, 0, "通道已关闭（无此标准流）",
                         "os::ClosedChannel::Write");
    }

    void Close() noexcept override { m_closed = true; }

    bool closed() const noexcept override { return m_closed; }

    const ChannelStats& stats() const noexcept override { return m_stats; }

protected:
    Result<std::size_t> Pull(std::chrono::milliseconds /*timeout*/) override {
        return MakeError(ProcErrorCode::kClosed, 0, "通道已关闭（无此标准流）",
                         "os::ClosedChannel::Pull");
    }

private:
    bool m_closed{true};
};

/// 关闭注入后端交回的父侧 fd。
///
/// @param handle [in] 后端返回的句柄集合；**所有权移交本函数**（只关 fd，不碰
///        子进程——Windows 上本模块没有能力等待/终止它）。
///
/// @note 这是**防御性回收**：正常路径不会走到（默认后端恒失败）。存在的理由
///       是 `Process::Spawn` 的 `backend` 是公开参数，调用方可以传入自定义后端；
///       若它声称成功，不回收这些 fd 就是确定的泄漏。
void CloseSpawnedFds(SpawnedProcess handle) noexcept {
    const std::intptr_t fds[3] = {handle.stdin_fd, handle.stdout_fd, handle.stderr_fd};
    for (const std::intptr_t fd : fds) {
        if (fd >= 0) {
            (void)::_close(static_cast<int>(fd));
        }
    }
}

/// 进程未持有通道时返回的共享已关闭通道；`closed()` 恒 true、读写恒 `kClosed`。
MessageChannel& ClosedChannel() {
    static ClosedChannelImpl channel;
    return channel;
}

}  // namespace

// ===========================================================================
// 纯逻辑：ToString 表（与 proc.cpp 逐字一致）
//
// 这三张表是**诊断契约**：Linux/Windows 必须给出同一个字符串，否则同一段日志
// 在两个平台上无法用同一个 grep 命中。改动时两处同步。
// ===========================================================================

const char* ToString(ProcErrorCode code) noexcept {
    switch (code) {
        case ProcErrorCode::kOk: return "ok";
        case ProcErrorCode::kInvalidArgument: return "invalid_argument";
        case ProcErrorCode::kSpawnFailed: return "spawn_failed";
        case ProcErrorCode::kExecFailed: return "exec_failed";
        case ProcErrorCode::kWaitFailed: return "wait_failed";
        case ProcErrorCode::kTimeout: return "timeout";
        case ProcErrorCode::kNotRunning: return "not_running";
        case ProcErrorCode::kPermissionDenied: return "permission_denied";
        case ProcErrorCode::kUnsupported: return "unsupported";
        case ProcErrorCode::kResourceLimit: return "resource_limit";
        case ProcErrorCode::kIoFailed: return "io_failed";
        case ProcErrorCode::kClosed: return "closed";
        case ProcErrorCode::kAgain: return "again";
        case ProcErrorCode::kQueueFull: return "queue_full";
        case ProcErrorCode::kChannelClosed: return "channel_closed";
        case ProcErrorCode::kShmFailed: return "shm_failed";
        case ProcErrorCode::kMqFailed: return "mq_failed";
        case ProcErrorCode::kPtyFailed: return "pty_failed";
        case ProcErrorCode::kInternal: return "internal";
    }
    return "unknown";
}

const char* ToString(LifecycleState state) noexcept {
    switch (state) {
        case LifecycleState::kCreated: return "created";
        case LifecycleState::kRunning: return "running";
        case LifecycleState::kTerminating: return "terminating";
        case LifecycleState::kKilled: return "killed";
        case LifecycleState::kReaped: return "reaped";
        case LifecycleState::kFailed: return "failed";
    }
    return "unknown";
}

const char* ToString(ProcEventType type) noexcept {
    switch (type) {
        case ProcEventType::kSpawn: return "spawn";
        case ProcEventType::kSpawnFailed: return "spawn_failed";
        case ProcEventType::kExit: return "exit";
        case ProcEventType::kTimeout: return "timeout";
        case ProcEventType::kKill: return "kill";
        case ProcEventType::kCondition: return "condition";
        case ProcEventType::kQuotaExceeded: return "quota_exceeded";
        case ProcEventType::kReap: return "reap";
        case ProcEventType::kIoError: return "io_error";
    }
    return "unknown";
}

/**
 * @brief 拼一行诊断：`[code] message (errno=N: strerror) @context`。
 *
 * @return 非空字符串；`system_error == 0` 时省略 `(errno=...)` 段，`context`
 *         为空时省略 `@context` 段——与 `proc.cpp` 的 Linux 版格式逐字一致。
 *
 * ## 定位
 * 错误桥接（`error_bridge.hpp`）与日志都依赖这个格式；`(errno=` 的出现与否
 * 被测试断言（`test_os_platform_contract.cpp` 的 errno fidelity 一节）。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；`strerror_s` 用栈上缓冲，不返回静态指针。
 * - 失败语义：`noexcept` 之外无异常路径（字符串分配可能抛 `bad_alloc`，与
 *   Linux 版一致，不做额外封装）。
 * - 不变量：返回串以 `[` 开头、以 code 的英文短名紧跟其后。
 */
std::string ProcError::ToString() const {
    // step1: 固定前缀 [code] + 中文诊断
    std::string text = "[";
    text += go2cpp::os::ToString(code);
    text += "] ";
    text += message;
    // step2: 有 errno 时追加系统文本（0 表示「无系统错误」，不写误导性的 errno=0）
    if (system_error != 0) {
        char buffer[256] = {};
        const bool resolved = ::strerror_s(buffer, sizeof(buffer), system_error) == 0;
        text += " (errno=";
        text += std::to_string(system_error);
        text += ": ";
        text += resolved ? buffer : "?";
        text += ")";
    }
    // step3: 有上下文时追加 @操作
    if (!context.empty()) {
        text += " @";
        text += context;
    }
    return text;
}

/**
 * @brief 信号编号转文本。
 *
 * @param signal [in] 信号编号；`0` 表示「无信号」，非法值返回 `SIG<number>`。
 * @return 静态字符串（线程安全）；未知编号用 `thread_local` 缓冲，**跨线程不共享**。
 *
 * ## 平台差异（重要）
 * Windows 的 CRT 信号编号与 POSIX **不同**（`SIGABRT` 在 MSVC 是 22、POSIX 是 6），
 * 因此这里按 **CRT 宏**映射，而不是硬编码 POSIX 数字。后果：
 * - `SIGINT(2)`/`SIGILL(4)`/`SIGFPE(8)`/`SIGSEGV(11)`/`SIGTERM(15)` 两平台同名；
 * - `SIGKILL(9)` 在 Windows 上返回 `"SIG9"`——Windows 根本没有该信号，
 *   伪造 `"SIGKILL"` 会让调用方以为能发这个信号（与「显式失败」原则冲突）。
 *
 * 本模块在 Windows 上**不产生**任何信号（`Process::Kill` 恒失败），所以本函数
 * 仅用于诊断/测试。
 */
const char* SignalName(int signal) noexcept {
    switch (signal) {
        case 0: return "SIG0";
        case SIGINT: return "SIGINT";
        case SIGILL: return "SIGILL";
        case SIGFPE: return "SIGFPE";
        case SIGSEGV: return "SIGSEGV";
        case SIGTERM: return "SIGTERM";
        case SIGABRT: return "SIGABRT";
#ifdef SIGBREAK
        case SIGBREAK: return "SIGBREAK";
#endif
        default: break;
    }
    static thread_local char unknown[32];
    std::snprintf(unknown, sizeof(unknown), "SIG%d", signal);
    return unknown;
}

/// 退出状态的人类可读形式（与 `proc.cpp` 逐字一致）。
std::string ExitStatus::ToString() const {
    if (!reaped) {
        return timed_out ? "not_reaped(timed_out)" : "not_reaped";
    }
    std::string text;
    if (exited) {
        text = "exited(" + std::to_string(exit_code) + ")";
    } else if (signaled) {
        text = "signaled(";
        text += SignalName(signal);
        text += ")";
    } else if (stopped) {
        text = "stopped(";
        text += SignalName(signal);
        text += ")";
    } else {
        text = "unknown";
    }
    if (timed_out) {
        text += " timed_out";
    }
    return text;
}

// ===========================================================================
// 时钟（纯内存 + std::this_thread，跨平台语义相同）
// ===========================================================================

namespace {

/// `Clock` 的真实实现：`steady_clock` + 线程睡眠。
///
/// @note Linux 版用 `ppoll`/裸 `nanosleep`（避免 hook 干扰）；Windows 上用
///       `std::this_thread::sleep_for`，语义同为「至少睡这么久」，且同样在
///       负/零时长时立即返回。
class RealClock final : public Clock {
public:
    std::chrono::steady_clock::time_point Now() const override {
        return std::chrono::steady_clock::now();
    }

    void SleepFor(std::chrono::milliseconds duration) override {
        if (duration.count() <= 0) {
            return;
        }
        std::this_thread::sleep_for(duration);
    }
};

}  // namespace

std::shared_ptr<Clock> MakeRealClock() {
    static const std::shared_ptr<Clock> clock = std::make_shared<RealClock>();
    return clock;
}

// ===========================================================================
// 进程：`Process::Impl` 与全部显式失败入口
// ===========================================================================

/// `Process` 的 PIMPL 载荷。
///
/// Windows 上**唯一**会被创建的时机是 `Spawn` 失败后记录 `kFailed` +
/// `last_error`（与 Linux 的失败路径同构）。没有 fd、没有子进程句柄，因此
/// 析构/移动不需要任何回收动作（`Teardown` 在这里是空操作）。
struct Process::Impl final {
    ProcessOptions options;
    std::shared_ptr<ProcessBackend> backend;
    pid_t pid{-1};
    pid_t ppid{-1};
    pid_t pgid{-1};
    LifecycleState state{LifecycleState::kCreated};
    ProcError last_error;
    std::string exec_path;
    bool valid{false};
};

Process::Process() noexcept = default;

Process::~Process() noexcept = default;

Process::Process(Process&& other) noexcept = default;

Process& Process::operator=(Process&& other) noexcept = default;

/**
 * @brief 启动子进程——Windows 上恒失败。
 *
 * @param options [in] 启动参数；`argv` 为空或 `argv[0]` 为空时返回
 *        `kInvalidArgument`（**参数错误与平台无关**，两平台一致），否则返回
 *        `kUnsupported + ENOSYS`。
 * @param out [out] 输出进程；不可为 `nullptr`（否则 `kInvalidArgument`）。
 *        失败时被重置为一个 `valid()==false`、`state()==kFailed` 且
 *        `last_error()` 记录了本次错误的对象——调用方可以直接读诊断。
 * @param backend [in] 可注入后端；默认后端在 Windows 上恒失败。若注入后端
 *        **声称成功**，本函数拒绝接管并返回 `kInternal`（本平台无法等待/终止
 *        子进程，接管只会泄漏），并关闭它交回的父侧 fd。
 *
 * @return 成功：Windows 上**不可能**（本函数永远返回失败）。
 *         `kInvalidArgument`：输出指针为空 / argv 为空——调用方**应该**修参数后重试；
 *         `kUnsupported`：平台没有该能力——调用方**不要**重试，改走平台分支。
 *
 * ## 定位
 * `Process` 生命周期的唯一起点。Windows 上它的价值是「给出**可断言的**失败」：
 * 测试与上层可以据此确认「没有子进程被创建」，而不是靠 `#ifdef` 猜。
 *
 * ## 步骤
 * step1. 校验输出指针（空指针立刻返回，避免上层拿未初始化对象）；
 * step2. 重置 `*out`（失败时不残留上一次的状态）；
 * step3. 校验 `argv`——这是**跨平台一致**的参数校验，必须先于平台判断；
 * step4. 走默认后端（Windows 上是 `UnsupportedBackend`），把它的错误原样上报，
 *        并把 `kFailed` 状态与诊断写进 `*out`；
 * step5. 若注入后端声称成功：拒绝接管、回收父侧 fd、返回 `kInternal`。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；不创建任何子进程，因此不存在 pid 竞态。
 * - 原子性：`*out` 的写入发生在返回前；失败路径也会写入（state/last_error）。
 * - 失败语义：不抛异常；返回后 `out->valid() == false`。
 * - 不变量：返回失败时**一定没有**新子进程存在，不会泄漏句柄。
 */
Result<void> Process::Spawn(const ProcessOptions& options, Process* out,
                            std::shared_ptr<ProcessBackend> backend) {
    // step1: 输出指针不可为空
    if (out == nullptr) {
        return MakeError(ProcErrorCode::kInvalidArgument, EINVAL, "输出指针为空",
                         "Process::Spawn");
    }
    // step2: 重置输出（失败时不残留旧状态）
    *out = Process();
    // step3: 参数校验（与平台无关，Linux/Windows 同语义）
    if (options.argv.empty() || options.argv[0].empty()) {
        State().spawn_failed.fetch_add(1, std::memory_order_relaxed);
        ProcEvent event;
        event.type = ProcEventType::kSpawnFailed;
        event.reason = "argv 为空";
        event.when = std::chrono::system_clock::now();
        EmitEvent(event);
        return MakeError(ProcErrorCode::kInvalidArgument, EINVAL, "argv 不能为空",
                         "Process::Spawn");
    }
    // step4: 走默认后端（Windows 上默认后端恒返回 kUnsupported + ENOSYS）
    if (!backend) {
        backend = DefaultProcessBackend();
    }
    auto spawned = backend->Spawn(options);
    if (!spawned.ok()) {
        State().spawn_failed.fetch_add(1, std::memory_order_relaxed);
        ProcEvent event;
        event.type = ProcEventType::kSpawnFailed;
        event.reason = spawned.error().message;
        event.when = std::chrono::system_clock::now();
        EmitEvent(event);
        auto failed = std::make_unique<Impl>();
        failed->backend = std::move(backend);
        failed->options = options;
        failed->state = LifecycleState::kFailed;
        failed->last_error = spawned.error();
        out->m_impl = std::move(failed);
        return spawned.error();
    }
    // step5: 注入后端**声称成功**——Windows 上没有 wait4/kill 接管它。若就此
    // 返回成功，调用方会拿到一个「所有操作都失败」的 Process，而后端创建的子
    // 进程无人回收（确定的泄漏）。所以拒绝接管，并回收它已打开的父侧 fd。
    State().spawn_failed.fetch_add(1, std::memory_order_relaxed);
    ProcEvent refused;
    refused.type = ProcEventType::kSpawnFailed;
    refused.reason = "注入后端在 Windows 上返回成功，本平台无能力接管";
    refused.when = std::chrono::system_clock::now();
    EmitEvent(refused);
    CloseSpawnedFds(std::move(spawned.value()));
    return MakeError(ProcErrorCode::kInternal, 0,
                     "Process::Spawn: 注入后端在 Windows 上返回成功；本平台无法等待/终止"
                     "子进程，已关闭其父侧 fd 并拒绝接管（见 WindowsCantDo）",
                     "Process::Spawn");
}

/// 启动子进程的便捷形式（`Process::Spawn` 的 `Result<Process>` 包装）。
///
/// @return Windows 上恒为失败（`kInvalidArgument` 或 `kUnsupported`）。
///         调用方**不要**把它当成可重试操作。
Result<Process> Spawn(const ProcessOptions& options,
                      std::shared_ptr<ProcessBackend> backend) {
    Process process;
    auto status = Process::Spawn(options, &process, std::move(backend));
    if (!status.ok()) {
        return status.error();
    }
    return process;
}

pid_t Process::pid() const noexcept { return m_impl ? m_impl->pid : -1; }
pid_t Process::ppid() const noexcept { return m_impl ? m_impl->ppid : -1; }
pid_t Process::pgid() const noexcept { return m_impl ? m_impl->pgid : -1; }
bool Process::valid() const noexcept { return m_impl && m_impl->valid; }
bool Process::reaped() const noexcept { return false; }
LifecycleState Process::state() const noexcept {
    return m_impl ? m_impl->state : LifecycleState::kCreated;
}
const std::string& Process::exec_path() const noexcept {
    static const std::string empty;
    return m_impl ? m_impl->exec_path : empty;
}
const ProcError& Process::last_error() const noexcept {
    static const ProcError empty;
    return m_impl ? m_impl->last_error : empty;
}

/// 查询进程状态——Windows 上恒返回 `kUnsupported + ENOSYS`（无 `/proc`）。
Result<ProcessInfo> Process::Info() const { return Unsupported("Process::Info"); }

/// 等待并回收——Windows 上恒返回 `kUnsupported + ENOSYS`（无 `wait4`）。
Result<ExitStatus> Process::Wait(std::chrono::milliseconds /*timeout*/) {
    return Unsupported("Process::Wait");
}

/**
 * @brief 非阻塞回收——Windows 上恒返回 `false` 并写 `kUnsupported`。
 *
 * @param out [out] 不写入（无退出状态可给）。
 * @param error [out] 可为 `nullptr`；非空时写入 `kUnsupported + ENOSYS`。
 * @return 恒 `false`。调用方**不要**把 `false` 理解成「进程还在跑」——
 *         必须检查 `error->ok()`：非 ok 表示「这个平台根本等不了」。
 */
bool Process::TryWait(ExitStatus* /*out*/, ProcError* error) {
    if (error != nullptr) {
        *error = Unsupported("Process::TryWait");
    }
    return false;
}

/// 发送信号——Windows 上恒返回 `kUnsupported + ENOSYS`（无 `kill`/进程组信号）。
Result<void> Process::Kill(int /*signal*/) { return Unsupported("Process::Kill"); }

/// 阶梯终止——Windows 上恒返回 `kUnsupported + ENOSYS`（无 TERM/KILL 阶梯）。
Result<void> Process::Terminate(std::chrono::milliseconds /*grace*/) {
    return Unsupported("Process::Terminate");
}

/// 向进程组发信号——Windows 上恒返回 `kUnsupported + ENOSYS`（无进程组）。
Result<void> Process::KillTree(int /*signal*/) { return Unsupported("Process::KillTree"); }

/// 是否存活——Windows 上恒 `false`（无进程句柄可查）。
bool Process::Alive() const noexcept { return false; }

Result<void> Process::SetNice(int /*nice*/) { return Unsupported("Process::SetNice"); }

Result<void> Process::SetAffinity(const std::vector<int>& /*cpus*/) {
    return Unsupported("Process::SetAffinity");
}

Result<void> Process::SetScheduling(int /*policy*/, int /*priority*/) {
    return Unsupported("Process::SetScheduling");
}

Result<void> Process::SetRlimit(const RLimitSetting& /*limit*/) {
    return Unsupported("Process::SetRlimit");
}

Result<void> Process::SetOomScore(int /*score*/) {
    return Unsupported("Process::SetOomScore");
}

/// 父进程侧通道——Windows 上恒返回共享的**已关闭**通道（`closed()==true`）。
MessageChannel& Process::channel(StdioStream /*stream*/) noexcept {
    return ClosedChannel();
}

MessageChannel& Process::stdin_channel() noexcept { return channel(StdioStream::kStdin); }
MessageChannel& Process::stdout_channel() noexcept { return channel(StdioStream::kStdout); }
MessageChannel& Process::stderr_channel() noexcept { return channel(StdioStream::kStderr); }

/// 父进程侧 fd——Windows 上恒 `-1`（没有管道被创建）。
int Process::native_fd(StdioStream /*stream*/) const noexcept { return -1; }

/// 关闭三条标准流——Windows 上是**幂等空操作**（本来就没有打开的流）。
void Process::CloseChannels() noexcept {}

/// 资源用量——Windows 上返回全零快照（没有可采样的数据源）。
ResourceUsage Process::Usage() const { return ResourceUsage{}; }

// ===========================================================================
// 一次性执行：`Run`（依赖 `Process`，Windows 上恒失败）
// ===========================================================================

/**
 * @brief 启动子进程并收集输出——Windows 上恒失败。
 *
 * @param options [in] 启动参数；`argv` 为空时得到 `kInvalidArgument`。
 * @param input [in] 要写入子进程 stdin 的数据；Windows 上不会写入任何字节。
 * @param on_spawn [in] 子进程创建成功后的回调；Windows 上**永远不会**被调用
 *        （没有子进程），调用方不应依赖它做清理。
 * @return 恒为失败（`kInvalidArgument` 或 `kUnsupported + ENOSYS`）；
 *         `RunResult` 不会产生。调用方**不要**重试。
 *
 * ## 定位
 * 跨平台代码里最常被误用的入口——它看起来「只是跑个命令」。Windows 上必须
 * 明确失败，否则会退化成「静默返回空输出 + 退出码 0」，让调用方误判成功。
 */
Result<RunResult> Run(const ProcessOptions& options, std::string_view /*input*/,
                      std::function<void(pid_t)> /*on_spawn*/) {
    Process process;
    auto status = Process::Spawn(options, &process);
    if (!status.ok()) {
        return status.error();
    }
    // 不可达：Windows 上 Spawn 恒失败。保留一条内部错误而不是返回「空成功」，
    // 是防止将来有人给 Spawn 加了半成品实现后，这里静默产出伪结果。
    return MakeError(ProcErrorCode::kInternal, 0,
                     "Run: Spawn 在 Windows 上不应成功（内部不一致）", "Run");
}

// ===========================================================================
// 观测：统计 / 事件 sink / 日志（纯内存，与 proc.cpp 同构）
// ===========================================================================

ProcStatsSnapshot StatsSnapshot() {
    ProcStatsSnapshot snapshot;
    snapshot.spawned = State().spawned.load(std::memory_order_relaxed);
    snapshot.spawn_failed = State().spawn_failed.load(std::memory_order_relaxed);
    snapshot.exited = State().exited.load(std::memory_order_relaxed);
    snapshot.signaled = State().signaled.load(std::memory_order_relaxed);
    snapshot.timed_out = State().timed_out.load(std::memory_order_relaxed);
    snapshot.killed = State().killed.load(std::memory_order_relaxed);
    snapshot.conditions = State().conditions.load(std::memory_order_relaxed);
    snapshot.reaped = State().reaped.load(std::memory_order_relaxed);
    snapshot.live = State().live.load(std::memory_order_relaxed);
    snapshot.open_fds = CountOpenFds();
    return snapshot;
}

void ResetStats() {
    State().spawned.store(0, std::memory_order_relaxed);
    State().spawn_failed.store(0, std::memory_order_relaxed);
    State().exited.store(0, std::memory_order_relaxed);
    State().signaled.store(0, std::memory_order_relaxed);
    State().timed_out.store(0, std::memory_order_relaxed);
    State().killed.store(0, std::memory_order_relaxed);
    State().conditions.store(0, std::memory_order_relaxed);
    State().reaped.store(0, std::memory_order_relaxed);
    State().live.store(0, std::memory_order_relaxed);
}

void SetEventSink(ProcEventSink sink) {
    std::lock_guard<std::mutex> lock(State().sink_mutex);
    State().event_sink = std::move(sink);
}

void SetStderrLineSink(StderrLineSink sink) {
    std::lock_guard<std::mutex> lock(State().sink_mutex);
    State().stderr_sink = std::move(sink);
}

void EnableDefaultLogging(bool enable) {
    if (enable) {
        SetEventSink(DefaultEventLog);
        SetStderrLineSink(DefaultStderrLog);
    } else {
        SetEventSink(nullptr);
        SetStderrLineSink(nullptr);
    }
    State().default_logging.store(enable, std::memory_order_relaxed);
}

/**
 * @brief 统计当前进程打开的 fd 数——Windows 上返回 `0`。
 *
 * @return 恒 `0`。**这个 0 表示「无法统计」，不表示「没有打开任何 fd」**。
 *
 * ## 为什么不做替代实现
 * Windows 的所谓「fd」有三个不相交的命名空间（CRT fd / HANDLE / SOCKET），
 * 要统计总数需要 `NtQuerySystemInformation(SystemExtendedHandleInformation)`
 * 且需要足够权限；返回值无法与 Linux 的 `/proc/self/fd` 条目数一一对应。
 * 与其给一个「看起来能用」的数字，不如按「无错误通道就用最小惊讶值」的约定
 * 返回 0——与 Linux 版**读目录失败时也返回 0** 的语义一致，调用方本来就
 * 必须容忍 0。
 */
std::size_t CountOpenFds() { return 0; }

/**
 * @brief 忽略 `SIGPIPE`——Windows 上是**幂等空操作**。
 *
 * ## 为什么不是「伪装成功」
 * 本函数的目标是「写已关闭管道时返回错误而不是杀进程」。Windows **没有**
 * SIGPIPE：向已关闭管道/套接字写会返回 `ERROR_NO_DATA`/`ERROR_BROKEN_PIPE`
 * 并由 `write` 转成 `errno=EPIPE`，进程不会被信号杀死。也就是说目标状态在
 * Windows 上**天然成立**，无操作就是正确行为，不属于「假装支持」。
 */
void IgnoreSigPipe() {}

void Cleanup() {
    SetEventSink(nullptr);
    SetStderrLineSink(nullptr);
    State().default_logging.store(false, std::memory_order_relaxed);
    ResetStats();
}

// ===========================================================================
// 配置默认值（与 proc.cpp 的 `LoadProcessDefaults` 逐字一致）
// ===========================================================================

ProcessDefaults LoadProcessDefaults() {
    ProcessDefaults defaults;
    defaults.grace = std::chrono::milliseconds(
        ReadIntConfig("os.proc.default_grace_ms", 5000));
    defaults.timeout = std::chrono::milliseconds(
        ReadIntConfig("os.proc.default_timeout_ms", 0));
    const int output_limit = ReadIntConfig("os.proc.max_output_bytes", 1 << 20);
    defaults.max_output_bytes =
        output_limit > 0 ? static_cast<std::size_t>(output_limit) : 0;
    defaults.supervisor_tick = std::chrono::milliseconds(
        ReadIntConfig("os.proc.supervisor_tick_ms", 50));
    const int workers = ReadIntConfig("os.proc.pool_workers", 4);
    defaults.pool_workers = workers > 0 ? static_cast<std::size_t>(workers) : 1;
    const int queue = ReadIntConfig("os.proc.pool_queue", 64);
    defaults.pool_queue = queue > 0 ? static_cast<std::size_t>(queue) : 1;
    defaults.forward_stderr = ReadBoolConfig("os.proc.forward_stderr", false);
    const int max_fds = ReadIntConfig("os.proc.max_open_fds", 0);
    defaults.max_open_fds = max_fds > 0 ? static_cast<std::size_t>(max_fds) : 0;
    defaults.max_rss_bytes = ReadUInt64Config("os.proc.max_rss_bytes", 0);
    const std::string action = ReadStringConfig("os.proc.quota_action", "ignore");
    if (action == "kill") {
        defaults.quota_action = QuotaAction::kKill;
    } else if (action == "warn") {
        defaults.quota_action = QuotaAction::kWarn;
    } else {
        defaults.quota_action = QuotaAction::kIgnore;
    }
    return defaults;
}

}  // namespace go2cpp::os

#else

#error "src/os/proc_win.cpp 只应在 Windows（_WIN32）构建中编译；Linux 实现在 src/os/proc.cpp"

#endif  // defined(_WIN32)
