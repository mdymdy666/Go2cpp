/**
 * @file proc_win.cpp
 * @brief Windows 的进程启动后端：`CreateProcessW` + `CreatePipe`（从 proc.cpp 搬出的死代码）。
 *
 * ## 为什么单独成一个 TU
 *
 * 这段实现原来写在 `src/os/proc.cpp` 的 `RealBackend::Spawn` **函数体内**（`proc.cpp`
 * 旧 919–1112 行），外面还套着 `#if defined(_WIN32)`；而整个 TU 早已被文件顶部的
 * `#if defined(_WIN32) ... #else` 判成非 Windows，所以它**从未被任何编译器解析过**：
 * 前两行就是函数体内 `namespace {` 与第二个 `RealBackend::Spawn` 定义，一展开即语法错误。
 *
 * 拆分依据：`important_docs/platform_diff_code/by-module/os.md` §0.4（P0-2）与 §1.8。
 * 拆分后 `proc.cpp` 只留 Linux 实现（`#if !defined(_WIN32)`），本文件由
 * `cmake/Go2CppModules.cmake` 的 `go2cpp_os` 在 `$<PLATFORM_ID:Windows>` 下加入，
 * 与 `src/concurrency/context_backend_win32.cpp` 的既有做法一致。
 *
 * ## 当前完成度（**不要高估**）
 *
 * | 能力 | 状态 |
 * |---|---|
 * | `Spawn`（CreatePipe + CreateProcessW + 父侧 fd） | 已搬出并修到可编译，**未经 Windows 实机运行验证** |
 * | `Wait` / `Kill` / `Query` / `Alive` | **未实现**（仅声明，见下方类注释） |
 * | `DefaultProcessBackend()` 的 Windows 版 | **未接线**（仍只在 `proc.cpp` 的 Linux 分支定义） |
 *
 * 因此 `go2cpp_os` 在 Windows 上**仍不可链接**——这与拆分前一致（拆分前 Windows 分支
 * 只有一个 `kWin32Unsupported` 常量）。本次的目标是让这段代码第一次真正进入编译，
 * 而不是声称 Windows 进程管理已经可用。后续接入清单见文末。
 */
#if defined(_WIN32)

#include "go2cpp/os/proc.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>  // _O_RDONLY / _O_WRONLY / _O_BINARY（CRT fd 标志）
#include <io.h>     // _open_osfhandle / _close

namespace go2cpp::os {
namespace {

// ===========================================================================
// 辅助函数（原 proc.cpp:920–967 的函数体内匿名 namespace，已提到文件级）
// ===========================================================================

/// @brief 把一个 Win32 管道句柄转成 CRT fd（失败返回 -1）。
///
/// @param handle [in] 要移交的句柄——**所有权移交给本函数**：成功时由 CRT fd 持有，
///        失败时本函数负责 `CloseHandle`，调用方不要再碰它。
/// @param flags  [in] `_O_*` 打开模式（`_O_RDONLY`/`_O_WRONLY` 与 `_O_BINARY` 按位或）。
/// @return `>= 0` 表示新的 CRT fd；`-1` 表示句柄无效或 `_open_osfhandle` 失败。
int HandleToFd(HANDLE handle, int flags) noexcept {
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return -1;
    }
    const int fd = ::_open_osfhandle(reinterpret_cast<intptr_t>(handle), flags);
    if (fd < 0) {
        ::CloseHandle(handle);
    }
    return fd;
}

/// @brief 按 Windows 命令行规则给单个参数加引号（含空格/制表/引号时）。
///
/// @note **已知限制**（保持搬出时的行为，未在本次修复）：本实现只在 `"` 前补一个
///       `\`，没有处理「参数以反斜杠结尾」的情形——`C:\dir\` 会被拼成 `"C:\dir\"`，
///       末尾引号被转义掉。正确算法见 MSDN《Parsing C++ Command-Line Arguments》
///       （连续 N 个反斜杠 + 引号要写 2N+1 个反斜杠）。本函数目前在 Linux 上无法
///       实测，故不在此处顺手改语义，登记为待验证项。
std::wstring QuoteArg(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    for (wchar_t ch : arg) {
        if (ch == L'"') {
            out.push_back(L'\\');
        }
        out.push_back(ch);
    }
    out.push_back(L'"');
    return out;
}

/// @brief UTF-8 → UTF-16。
///
/// @param s [in] UTF-8 字节串（可为空；非法序列由 `MultiByteToWideChar` 丢弃）。
/// @return 转换结果；空输入或转换失败返回空串（调用方按「无此参数」处理）。
std::wstring ToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int need = ::MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                           static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(need), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                          out.data(), need);
    return out;
}

// ===========================================================================
// Windows 后端
// ===========================================================================

/**
 * @brief 基于 `CreateProcessW` 的进程后端（`ProcessBackend` 的 Windows 实现）。
 *
 * @note 目前**只实现 `Spawn`**。`Wait`/`Kill`/`Query`/`Alive` 仍是声明（纯虚接口要求），
 *       定义要等 Windows 实机接入时按 `os.md` §1.5/§1.6 的迁移方案补：
 *       `Wait`→`OpenProcess(SYNCHRONIZE)` + `WaitForSingleObject` + `GetExitCodeProcess`；
 *       `Kill`→`TerminateProcess`（`SIGTERM` 先 `GenerateConsoleCtrlEvent`）；
 *       `Query`→`GetProcessTimes` + `GetProcessMemoryInfo`；`Alive`→`WaitForSingleObject(h, 0)`。
 *       在补齐之前**不要**把它接到 `DefaultProcessBackend()`——否则会得到一个
 *       「能起进程、不能等/杀」的半成品（这正是 proc.cpp 旧注释极力避免的）。
 */
class RealBackend final : public ProcessBackend {
public:
    Result<SpawnedProcess> Spawn(const ProcessOptions& options) override;
    Result<ExitStatus> Wait(pid_t pid, std::chrono::milliseconds timeout) override;
    Result<void> Kill(pid_t pid, int signal) override;
    Result<ProcessInfo> Query(pid_t pid) override;
    bool Alive(pid_t pid) override;
};

/**
 * @brief 按选项 `CreatePipe` + `CreateProcessW` 起一个子进程，返回父侧 fd。
 *
 * @param options [in] 启动参数；`argv` 不可为空；`use_pty`/`nice`/`cpu_affinity`/
 *        `sched_policy`/`new_session`/`set_umask`/`oom_score_adj`/`uid`/`gid`/
 *        `set_groups`/`rlimits` 在 Windows 上不支持，命中即返回 `kUnsupported`。
 *
 * @return
 * - 成功 `SpawnedProcess`：子进程已启动，父侧三条管道已转成 CRT fd——调用方**必须**接管并关闭；
 * - 失败 `ProcError`：参数非法/`CreatePipe`/`CreateProcessW` 失败——调用方**必须**按 code 区分
 *   「参数不支持」与「环境错误」，不要重试前者。
 *
 * ## 定位
 * Windows 侧进程生命周期的唯一起点。错了会怎样：子进程侧句柄没关 → 父侧读管道永不 EOF
 * （`Run` 直接挂死）；环境块编码标志漏了 → 中文环境变量变乱码；fd 转换失败没回收 → 句柄泄漏。
 *
 * ## 步骤
 * step1. 校验 argv 与不支持的选项（明确报错，不静默忽略）；
 * step2. 拼命令行 `lpCommandLine`（argv[0] 另作 `lpApplicationName`）；
 * step3. 构造 UTF-16 环境块（`\0` 分隔、`\0\0` 结尾）；
 * step4. 按 `StdioMode` 为三流建管道 / 开 `NUL` / 继承父句柄；
 * step5. `CreateProcessW`，失败时关闭父侧句柄后返回；
 * step6. 关闭子进程侧的重复句柄（否则管道 EOF 永远不会到达父进程），再把父侧句柄转成 fd。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；本函数不碰协程调度，也不经过 Hook。
 * - 原子性：`CreateProcessW` 成功即视为已启动，后续 fd 转换失败会回收已建句柄并返回错误。
 * - 失败语义：返回错误码而非抛异常；失败后不留下子进程。
 * - 不变量：成功返回时 `pid` 有效且三条管道（若要求）已可读写。
 */
// [[maybe_unused]]：本 TU 的 backend 还没有接线（DefaultProcessBackend 未在
// Windows 定义，Wait/Kill 也还没有实现），匿名 namespace 内「定义但未使用」的
// 成员函数会触发 -Wunused-function。接完线之后应删掉该属性。
[[maybe_unused]] Result<SpawnedProcess> RealBackend::Spawn(const ProcessOptions& options) {
    if (options.argv.empty() || options.argv[0].empty()) {
        return MakeError(ProcErrorCode::kInvalidArgument, EINVAL, "argv 不能为空",
                         "Process::Spawn");
    }
    // step1: 拒绝不支持的选项（明确报错，不静默忽略）
    if (!options.cpu_affinity.empty() || options.sched_policy != -1 ||
        options.nice != 0) {
        return MakeError(ProcErrorCode::kUnsupported, ENOSYS,
                         "Windows 不支持 nice/cpu_affinity/sched_policy",
                         "Process::Spawn");
    }
    if (options.new_session || options.set_umask ||
        options.oom_score_adj != -2147483647 - 1 || options.uid.has_value() ||
        options.gid.has_value() || options.set_groups ||
        !options.rlimits.empty()) {
        return MakeError(ProcErrorCode::kUnsupported, ENOSYS,
                         "Windows 不支持 new_session/umask/oom/uid/gid/rlimits",
                         "Process::Spawn");
    }
    if (options.stdin_mode == StdioMode::kPty ||
        options.stdout_mode == StdioMode::kPty ||
        options.stderr_mode == StdioMode::kPty) {
        return MakeError(ProcErrorCode::kUnsupported, ENOSYS,
                         "Windows 无 PTY（posix_openpt）", "Process::Spawn");
    }

    // step2: 构造命令行（argv[0] 作为 lpApplicationName，整串作为 lpCommandLine）
    std::wstring cmdline;
    for (std::size_t i = 0; i < options.argv.size(); ++i) {
        if (i != 0) cmdline.push_back(L' ');
        cmdline += QuoteArg(ToWide(options.argv[i]));
    }
    const std::wstring app = ToWide(options.argv[0]);

    // step3: 构造环境块（\0 分隔 + \0\0 结尾）
    std::wstring env_block;
    if (!options.env_clear) {
        // 继承父环境：GetEnvironmentStringsW 返回「\0 分隔、双 \0 结尾」的块，
        // 必须先取长度再整块复制——直接 assign(parent) 只会复制第一段。
        LPWCH parent = ::GetEnvironmentStringsW();
        if (parent != nullptr) {
            std::size_t length = 0;
            while (parent[length] != L'\0') {
                length += std::wcslen(parent + length) + 1;
            }
            env_block.assign(parent, length);
            ::FreeEnvironmentStringsW(parent);
            if (!env_block.empty() && env_block.back() == L'\0') {
                env_block.pop_back();  // 去掉一个 \0，下面统一补
            }
        }
    }
    for (const auto& kv : options.env) {
        env_block += ToWide(kv);
        env_block.push_back(L'\0');
    }
    if (env_block.empty() || env_block.back() != L'\0') {
        env_block.push_back(L'\0');
    }
    env_block.push_back(L'\0');

    // step4: 建三条标准流（kPipe: CreatePipe；kInherit: 用父句柄；kNull: NUL）
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE child_in = nullptr, child_out = nullptr, child_err = nullptr;
    HANDLE parent_in = nullptr, parent_out = nullptr, parent_err = nullptr;
    auto make_pipe = [&](HANDLE* read_end, HANDLE* write_end) -> bool {
        if (!::CreatePipe(read_end, write_end, &sa, 0)) return false;
        ::SetHandleInformation(*write_end, HANDLE_FLAG_INHERIT, 0);
        return true;
    };

    if (options.stdin_mode == StdioMode::kPipe) {
        if (!make_pipe(&child_in, &parent_in)) {
            return MakeError(ProcErrorCode::kSpawnFailed,
                             static_cast<int>(::GetLastError()),
                             "CreatePipe(stdin) 失败", "Process::Spawn");
        }
    } else if (options.stdin_mode == StdioMode::kNull) {
        child_in = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ, &sa,
                                 OPEN_EXISTING, 0, nullptr);
    } else {
        child_in = ::GetStdHandle(STD_INPUT_HANDLE);
    }
    if (options.stdout_mode == StdioMode::kPipe) {
        if (!make_pipe(&parent_out, &child_out)) {
            return MakeError(ProcErrorCode::kSpawnFailed,
                             static_cast<int>(::GetLastError()),
                             "CreatePipe(stdout) 失败", "Process::Spawn");
        }
    } else if (options.stdout_mode == StdioMode::kNull) {
        child_out = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa,
                                  OPEN_EXISTING, 0, nullptr);
    } else {
        child_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (options.stderr_mode == StdioMode::kPipe) {
        if (!make_pipe(&parent_err, &child_err)) {
            return MakeError(ProcErrorCode::kSpawnFailed,
                             static_cast<int>(::GetLastError()),
                             "CreatePipe(stderr) 失败", "Process::Spawn");
        }
    } else if (options.stderr_mode == StdioMode::kNull) {
        child_err = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa,
                                  OPEN_EXISTING, 0, nullptr);
    } else {
        child_err = ::GetStdHandle(STD_ERROR_HANDLE);
    }
    // 子进程侧句柄必须可继承且有效；否则 CreateProcessW 会把无效值塞进子进程的 0/1/2。
    if (child_in == INVALID_HANDLE_VALUE || child_out == INVALID_HANDLE_VALUE ||
        child_err == INVALID_HANDLE_VALUE) {
        const int err = static_cast<int>(::GetLastError());
        if (parent_in) ::CloseHandle(parent_in);
        if (parent_out) ::CloseHandle(parent_out);
        if (parent_err) ::CloseHandle(parent_err);
        return MakeError(ProcErrorCode::kSpawnFailed, err,
                         "打开 NUL 设备失败", "Process::Spawn");
    }

    // step5: CreateProcessW
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_in;
    si.hStdOutput = child_out;
    si.hStdError = child_err;
    PROCESS_INFORMATION pi{};
    const std::wstring cwd = ToWide(options.cwd);
    // 环境块是 UTF-16，必须带 CREATE_UNICODE_ENVIRONMENT，否则 Windows 按 ANSI 解析
    // （中文环境变量会乱码）。lpApplicationName 已给出完整路径，无需 PATH 搜索。
    const DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    const BOOL ok = ::CreateProcessW(
        app.c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags,
        env_block.empty() ? nullptr : env_block.data(),
        cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!ok) {
        const int err = static_cast<int>(::GetLastError());
        if (child_in != nullptr && child_in != INVALID_HANDLE_VALUE) ::CloseHandle(child_in);
        if (child_out != nullptr && child_out != INVALID_HANDLE_VALUE) ::CloseHandle(child_out);
        if (child_err != nullptr && child_err != INVALID_HANDLE_VALUE) ::CloseHandle(child_err);
        if (parent_in) ::CloseHandle(parent_in);
        if (parent_out) ::CloseHandle(parent_out);
        if (parent_err) ::CloseHandle(parent_err);
        return MakeError(ProcErrorCode::kSpawnFailed, err, "CreateProcessW 失败",
                         "Process::Spawn");
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);  // Wait/Kill 用 OpenProcess(pid) 重新打开

    // step6: 关闭子进程侧的重复句柄。父进程仍持有同名管道的另一端，
    // 不关这一侧，读端就永远等不到 EOF（Run 会挂死）。
    if (child_in != nullptr && child_in != INVALID_HANDLE_VALUE &&
        child_in != ::GetStdHandle(STD_INPUT_HANDLE)) {
        ::CloseHandle(child_in);
    }
    if (child_out != nullptr && child_out != INVALID_HANDLE_VALUE &&
        child_out != ::GetStdHandle(STD_OUTPUT_HANDLE)) {
        ::CloseHandle(child_out);
    }
    if (child_err != nullptr && child_err != INVALID_HANDLE_VALUE &&
        child_err != ::GetStdHandle(STD_ERROR_HANDLE)) {
        ::CloseHandle(child_err);
    }

    // 组装 SpawnedProcess（父侧管道转 fd）；任一转换失败都要把已转换的 fd 回收。
    const int stdin_fd = parent_in ? HandleToFd(parent_in, _O_WRONLY | _O_BINARY) : -1;
    const int stdout_fd = parent_out ? HandleToFd(parent_out, _O_RDONLY | _O_BINARY) : -1;
    const int stderr_fd = parent_err ? HandleToFd(parent_err, _O_RDONLY | _O_BINARY) : -1;
    const bool fd_failed = (parent_in != nullptr && stdin_fd < 0) ||
                           (parent_out != nullptr && stdout_fd < 0) ||
                           (parent_err != nullptr && stderr_fd < 0);
    if (fd_failed) {
        // HandleToFd 失败时已自行 CloseHandle 对应句柄，这里只回收已成功的 fd。
        if (stdin_fd >= 0) ::close(stdin_fd);
        if (stdout_fd >= 0) ::close(stdout_fd);
        if (stderr_fd >= 0) ::close(stderr_fd);
        return MakeError(ProcErrorCode::kResourceLimit, EBADF,
                         "_open_osfhandle 转换管道句柄失败", "Process::Spawn");
    }

    SpawnedProcess out{};
    out.pid = static_cast<pid_t>(pi.dwProcessId);
    out.ppid = static_cast<pid_t>(::GetCurrentProcessId());
    // Windows 没有 POSIX 进程组：pid 只是占位符。上层 `Kill(-pgid)`/`KillTree`
    // 在 Windows 上应显式返回 `kUnsupported`，不能拿这个值当真进程组用。
    out.pgid = out.pid;
    out.stdin_fd = stdin_fd;
    out.stdout_fd = stdout_fd;
    out.stderr_fd = stderr_fd;
    out.pty = false;
    out.started_monotonic = std::chrono::steady_clock::now();
    out.started_wall = std::chrono::system_clock::now();
    // /proc/<pid>/stat 快照：Windows 无 /proc，has_stat=false
    out.has_stat = false;
    return out;
}

// ===========================================================================
// 待接线清单（补齐前不要接 DefaultProcessBackend）
// ===========================================================================
//
// 1. Wait/WaitFor：OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION)
//    → WaitForSingleObject → GetExitCodeProcess（os.md §1.6）。
// 2. Kill：TerminateProcess；SIGTERM 先 GenerateConsoleCtrlEvent（需要
//    CREATE_NEW_PROCESS_GROUP，当前 Spawn 没设）。
// 3. Query：GetProcessTimes + GetProcessMemoryInfo + GetPriorityClass（不读 /proc）。
// 4. Alive：WaitForSingleObject(h, 0) == WAIT_TIMEOUT。
// 5. DefaultProcessBackend()：在 Windows 分支返回 make_shared<RealBackend>()，
//    并同时补齐 proc.cpp 里 Process/Run 的 Windows 版——否则链接仍缺符号。

}  // namespace
}  // namespace go2cpp::os

#else

#error "src/os/proc_win.cpp 只应在 Windows（_WIN32）构建中编译；Linux 实现在 src/os/proc.cpp"

#endif  // defined(_WIN32)
