// Cross-platform contract tests for go2cpp::os process backend.
//
// Linux: the real POSIX backend must spawn, wait and kill a child process.
// Windows: DefaultProcessBackend() must return a NON-NULL backend whose every
// operation fails explicitly with kUnsupported + ENOSYS (never nullptr, never
// a silent success, never a link error).
//
// The Windows section also pins down EVERY public entry point of proc.hpp:
// each one must either work as pure memory (ToString tables, clock, stats) or
// fail with kUnsupported + ENOSYS + a non-empty diagnostic. That is what makes
// the "placeholder means explicit failure" rule testable instead of a promise.
//
// NOTE: this file is ASCII-only on purpose (see project rule for new tests).
#include "go2cpp/os/channel.hpp"
#include "go2cpp/os/error_bridge.hpp"
#include "go2cpp/os/proc.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <poll.h>
#include <unistd.h>
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        std::fprintf(stderr, "[os-proc] FAILED: %s\n", what);
        ++g_failures;
    }
}

bool MessageContains(const go2cpp::error::ErrorPtr& error, const char* needle) {
    return error != nullptr && error->Message().find(needle) != std::string::npos;
}

void CheckBridged(const go2cpp::error::ErrorPtr& error, const char* code_name,
                  const char* what) {
    Check(error != nullptr, what);
    if (error == nullptr) {
        return;
    }
    Check(error->Code() == go2cpp::error::ErrorCode::kPlatformUnsupported, what);
    Check(MessageContains(error, code_name), what);
}

/// A platform-missing failure must be kUnsupported + ENOSYS + non-empty text.
void CheckUnsupported(const go2cpp::os::ProcError& error, const char* what) {
    Check(error.code == go2cpp::os::ProcErrorCode::kUnsupported, what);
    Check(error.system_error == ENOSYS, what);
    Check(!error.message.empty(), what);
    Check(!error.context.empty(), what);
}

#if defined(_WIN32)
void CheckWindowsPureMemory() {
    using go2cpp::os::ProcErrorCode;
    // The three ToString tables are the cross-platform diagnostic contract.
    Check(std::strcmp(go2cpp::os::ToString(ProcErrorCode::kUnsupported), "unsupported") == 0,
          "windows: ToString(kUnsupported)");
    Check(std::strcmp(go2cpp::os::ToString(ProcErrorCode::kTimeout), "timeout") == 0,
          "windows: ToString(kTimeout)");
    Check(std::strcmp(go2cpp::os::ToString(go2cpp::os::LifecycleState::kFailed), "failed") == 0,
          "windows: ToString(kFailed)");
    Check(std::strcmp(go2cpp::os::ToString(go2cpp::os::ProcEventType::kSpawnFailed),
                      "spawn_failed") == 0,
          "windows: ToString(kSpawnFailed)");

    // SignalName uses CRT numbers on Windows: the shared ones keep POSIX names,
    // a POSIX-only number (9 = SIGKILL) must NOT pretend to exist.
    Check(std::strcmp(go2cpp::os::SignalName(SIGTERM), "SIGTERM") == 0,
          "windows: SignalName(SIGTERM)");
    Check(std::strcmp(go2cpp::os::SignalName(SIGINT), "SIGINT") == 0,
          "windows: SignalName(SIGINT)");
    Check(std::strcmp(go2cpp::os::SignalName(9), "SIG9") == 0,
          "windows: SignalName(9) must not fake SIGKILL");
    Check(go2cpp::os::SignalName(-1) != nullptr, "windows: SignalName(-1) is textual");

    go2cpp::os::ExitStatus status;
    Check(status.ToString() == "not_reaped", "windows: ExitStatus::ToString default");
    status.reaped = true;
    status.exited = true;
    status.exit_code = 3;
    Check(status.ToString() == "exited(3)", "windows: ExitStatus::ToString exited");
    status.exited = false;
    status.signaled = true;
    status.signal = SIGTERM;
    Check(status.ToString() == "signaled(SIGTERM)", "windows: ExitStatus::ToString signaled");

    const auto error = go2cpp::os::MakeError(ProcErrorCode::kUnsupported, ENOSYS, "why", "ctx");
    const std::string text = error.ToString();
    Check(text.rfind("[unsupported] why", 0) == 0, "windows: ProcError::ToString prefix");
    Check(text.find("ctx") != std::string::npos, "windows: ProcError::ToString context");
    const std::string no_errno =
        go2cpp::os::MakeError(ProcErrorCode::kInternal, 0, "m").ToString();
    Check(no_errno.find("errno=") == std::string::npos,
          "windows: ProcError::ToString omits errno=0");

    // Clock: pure memory + thread sleep, must really work on Windows.
    const auto clock = go2cpp::os::MakeRealClock();
    Check(clock != nullptr, "windows: MakeRealClock must not be null");
    if (clock != nullptr) {
        const auto before = clock->Now();
        clock->SleepFor(std::chrono::milliseconds(0));
        Check(clock->Now() >= before, "windows: Clock::SleepFor(0) must not go back");
    }

    // Stats / sinks / cleanup are pure memory and must be usable.
    go2cpp::os::ResetStats();
    go2cpp::os::SetEventSink([](const go2cpp::os::ProcEvent&) {});
    go2cpp::os::SetStderrLineSink([](const go2cpp::os::StderrLine&) {});
    go2cpp::os::EnableDefaultLogging(false);
    go2cpp::os::Cleanup();
    const auto stats = go2cpp::os::StatsSnapshot();
    Check(stats.spawned == 0 && stats.live == 0, "windows: StatsSnapshot is zeroed");
    // CountOpenFds is documented as "0 = cannot count on Windows".
    Check(go2cpp::os::CountOpenFds() == 0, "windows: CountOpenFds reports 0");
    go2cpp::os::IgnoreSigPipe();  // no SIGPIPE on Windows: idempotent no-op

    const auto defaults = go2cpp::os::LoadProcessDefaults();
    Check(defaults.grace.count() >= 0, "windows: LoadProcessDefaults grace");
    Check(defaults.pool_workers >= 1, "windows: LoadProcessDefaults clamps workers");
    Check(defaults.pool_queue >= 1, "windows: LoadProcessDefaults clamps queue");
}

// A backend that LIES about success: it returns a SpawnedProcess without any
// child process behind it. Windows must reject it instead of handing back a
// Process that can neither wait nor kill (and would leak the child).
class FakeSuccessBackend final : public go2cpp::os::ProcessBackend {
public:
    go2cpp::os::Result<go2cpp::os::SpawnedProcess> Spawn(
        const go2cpp::os::ProcessOptions& /*options*/) override {
        go2cpp::os::SpawnedProcess handle;
        handle.pid = 4242;
        return handle;
    }

    go2cpp::os::Result<go2cpp::os::ExitStatus> Wait(pid_t /*pid*/,
                                                    std::chrono::milliseconds /*timeout*/) override {
        return go2cpp::os::MakeError(go2cpp::os::ProcErrorCode::kUnsupported, ENOSYS,
                                     "fake", "fake");
    }

    go2cpp::os::Result<void> Kill(pid_t /*pid*/, int /*signal*/) override {
        return go2cpp::os::MakeError(go2cpp::os::ProcErrorCode::kUnsupported, ENOSYS,
                                     "fake", "fake");
    }

    go2cpp::os::Result<go2cpp::os::ProcessInfo> Query(pid_t /*pid*/) override {
        return go2cpp::os::MakeError(go2cpp::os::ProcErrorCode::kUnsupported, ENOSYS,
                                     "fake", "fake");
    }

    bool Alive(pid_t /*pid*/) override { return false; }
};

void CheckWindowsProcessEntries() {
    using go2cpp::os::Process;
    using go2cpp::os::ProcessOptions;
    using go2cpp::os::ProcErrorCode;

    // 1. A default-constructed Process owns nothing and must answer safely.
    Process process;
    Check(!process.valid(), "windows: default Process is invalid");
    Check(!process.reaped(), "windows: default Process is not reaped");
    Check(process.pid() == -1 && process.ppid() == -1 && process.pgid() == -1,
          "windows: default Process has no pid");
    Check(process.state() == go2cpp::os::LifecycleState::kCreated,
          "windows: default Process state is kCreated");
    Check(process.exec_path().empty(), "windows: default Process has no exec_path");
    Check(process.last_error().ok(), "windows: default Process has no last_error");
    Check(!process.Alive(), "windows: default Process is not alive");
    Check(process.native_fd(go2cpp::os::StdioStream::kStdin) == -1,
          "windows: native_fd is -1");

    // The channel accessors must return a REAL closed channel, not a null ref.
    Check(process.stdin_channel().closed(), "windows: stdin channel is closed");
    Check(process.stdout_channel().closed(), "windows: stdout channel is closed");
    Check(process.stderr_channel().closed(), "windows: stderr channel is closed");
    Check(process.channel(go2cpp::os::StdioStream::kStderr).closed(),
          "windows: channel(kStderr) is closed");

    // 2. Every operation fails explicitly.
    CheckUnsupported(process.Info().error(), "windows: Process::Info");
    CheckUnsupported(process.Wait(go2cpp::os::kNoWait).error(), "windows: Process::Wait");
    go2cpp::os::ExitStatus try_status;
    go2cpp::os::ProcError try_error;
    Check(!process.TryWait(&try_status, &try_error), "windows: TryWait returns false");
    CheckUnsupported(try_error, "windows: Process::TryWait error");
    CheckUnsupported(process.Kill(SIGTERM).error(), "windows: Process::Kill");
    CheckUnsupported(process.Terminate(std::chrono::milliseconds(1)).error(),
                     "windows: Process::Terminate");
    CheckUnsupported(process.KillTree(SIGTERM).error(), "windows: Process::KillTree");
    CheckUnsupported(process.SetNice(0).error(), "windows: Process::SetNice");
    CheckUnsupported(process.SetAffinity(std::vector<int>{0}).error(),
                     "windows: Process::SetAffinity");
    CheckUnsupported(process.SetScheduling(0, 0).error(), "windows: Process::SetScheduling");
    go2cpp::os::RLimitSetting limit;
    limit.resource = 1;
    CheckUnsupported(process.SetRlimit(limit).error(), "windows: Process::SetRlimit");
    CheckUnsupported(process.SetOomScore(0).error(), "windows: Process::SetOomScore");
    process.CloseChannels();  // idempotent no-op, must not crash
    const auto usage = process.Usage();
    Check(usage.open_fds == 0 && usage.peak_rss_bytes == 0,
          "windows: Usage is a zero snapshot");

    // 3. Spawn: argument errors stay kInvalidArgument (platform independent);
    //    a valid request fails with kUnsupported and records the diagnostic.
    ProcessOptions empty_options;
    Process invalid;
    const auto empty_status = Process::Spawn(empty_options, &invalid);
    Check(!empty_status.ok(), "windows: empty argv must fail");
    Check(empty_status.error().code == ProcErrorCode::kInvalidArgument,
          "windows: empty argv must report kInvalidArgument");
    Check(!invalid.valid(), "windows: failed Spawn leaves an invalid Process");
    Check(Process::Spawn(empty_options, nullptr).error().code ==
              ProcErrorCode::kInvalidArgument,
          "windows: null out pointer must report kInvalidArgument");

    ProcessOptions options;
    options.argv = {"cmd.exe", "/c", "echo hi"};
    Process spawned_process;
    const auto spawn_status = Process::Spawn(options, &spawned_process);
    CheckUnsupported(spawn_status.error(), "windows: Process::Spawn");
    Check(!spawned_process.valid(), "windows: Spawn must not mark the Process valid");
    Check(spawned_process.state() == go2cpp::os::LifecycleState::kFailed,
          "windows: Spawn records kFailed");
    Check(!spawned_process.last_error().ok(), "windows: Spawn records last_error");
    Check(!spawned_process.last_error().message.empty(),
          "windows: Spawn last_error has a message");

    const auto free_spawn = go2cpp::os::Spawn(options);
    CheckUnsupported(free_spawn.error(), "windows: free Spawn");

    // A backend that claims success must be refused, not silently accepted.
    go2cpp::os::Process refused;
    const auto injected = Process::Spawn(options, &refused,
                                         std::make_shared<FakeSuccessBackend>());
    Check(!injected.ok(), "windows: a lying backend must not report success");
    Check(injected.error().code == ProcErrorCode::kInternal,
          "windows: a lying backend reports kInternal");
    Check(!refused.valid(), "windows: a lying backend leaves the Process invalid");

    // 4. Run must never fabricate a successful empty result.
    const auto run = go2cpp::os::Run(options, "ignored");
    CheckUnsupported(run.error(), "windows: Run");
}

void CheckWindowsUnsupportedBackend() {
    const auto backend = go2cpp::os::DefaultProcessBackend();
    // The single most important assertion of this file: a null backend would
    // crash callers instead of returning an error.
    Check(backend != nullptr, "windows: DefaultProcessBackend must not be null");

    go2cpp::os::ProcessOptions options;
    options.argv = {"cmd.exe", "/c", "echo hi"};
    const auto spawned = backend->Spawn(options);
    Check(!spawned.ok(), "windows: Spawn must fail explicitly");
    CheckUnsupported(spawned.error(), "windows: backend Spawn");
    CheckBridged(go2cpp::os::ToErrorPtr(spawned.error()), "kUnsupported",
                 "windows: Spawn error must bridge to kPlatformUnsupported");

    const auto waited = backend->Wait(4242, std::chrono::milliseconds(0));
    Check(!waited.ok(), "windows: Wait must fail explicitly");
    CheckUnsupported(waited.error(), "windows: backend Wait");

    const auto killed = backend->Kill(4242, 9);
    Check(!killed.ok(), "windows: Kill must fail explicitly");
    CheckUnsupported(killed.error(), "windows: backend Kill");

    const auto queried = backend->Query(4242);
    Check(!queried.ok(), "windows: Query must fail explicitly");
    CheckUnsupported(queried.error(), "windows: backend Query");

    Check(!backend->Alive(4242), "windows: Alive must report false");
}
#else
void CheckLinuxBackend() {
    const auto backend = go2cpp::os::DefaultProcessBackend();
    Check(backend != nullptr, "linux: DefaultProcessBackend must not be null");

    // 1. Backend-level spawn: run /bin/echo and read its stdout pipe.
    go2cpp::os::ProcessOptions echo_options;
    echo_options.argv = {"/bin/echo", "hi"};
    echo_options.stdout_mode = go2cpp::os::StdioMode::kPipe;
    const auto spawned = backend->Spawn(echo_options);
    Check(spawned.ok(), "linux: backend Spawn must succeed");
    if (spawned.ok()) {
        const auto& process = spawned.value();
        Check(process.pid > 0, "linux: backend Spawn must return a pid");
        struct ::pollfd waiting {};
        waiting.fd = static_cast<int>(process.stdout_fd);
        waiting.events = POLLIN;
        const int ready = ::poll(&waiting, 1, 2000);
        Check(ready == 1, "linux: child stdout must become readable");
        char buffer[16] = {};
        const auto count =
            ready == 1
                ? ::read(static_cast<int>(process.stdout_fd), buffer, sizeof(buffer))
                : static_cast<ssize_t>(-1);
        Check(count == 3 && std::strncmp(buffer, "hi\n", 3) == 0,
              "linux: child stdout must be readable");
        const auto waited = backend->Wait(process.pid, go2cpp::os::kWaitForever);
        Check(waited.ok() && waited.value().exited && waited.value().exit_code == 0,
              "linux: backend Wait must report exit code 0");
    }

    // 2. Process RAII wrapper.
    go2cpp::os::Process process;
    const auto spawn_status = go2cpp::os::Process::Spawn(echo_options, &process);
    Check(spawn_status.ok(), "linux: Process::Spawn must succeed");
    if (spawn_status.ok()) {
        Check(process.pid() > 0 && process.valid(), "linux: Process must be valid");
        const auto waited = process.Wait(go2cpp::os::kWaitForever);
        Check(waited.ok() && waited.value().ok(), "linux: Process::Wait must succeed");
    }

    // 3. Run() collects stdout and stdin, and handles timeouts.
    const auto run = go2cpp::os::Run(echo_options, "ignored input");
    Check(run.ok(), "linux: Run must succeed");
    if (run.ok()) {
        Check(run.value().standard_output == "hi\n", "linux: Run must collect stdout");
        Check(run.value().status.ok(), "linux: Run status must be ok");
    }

    // 4. Kill: SIGKILL a sleeping child, Wait must observe the signal.
    go2cpp::os::ProcessOptions sleep_options;
    sleep_options.argv = {"/bin/sleep", "30"};
    sleep_options.stdout_mode = go2cpp::os::StdioMode::kNull;
    sleep_options.stderr_mode = go2cpp::os::StdioMode::kNull;
    go2cpp::os::Process sleeper;
    if (go2cpp::os::Process::Spawn(sleep_options, &sleeper).ok()) {
        Check(sleeper.Kill(9).ok(), "linux: Kill(SIGKILL) must succeed");
        const auto waited = sleeper.Wait(go2cpp::os::kWaitForever);
        Check(waited.ok() && waited.value().signaled && waited.value().signal == 9,
              "linux: Wait must report SIGKILL");
    } else {
        Check(false, "linux: spawn /bin/sleep must succeed");
    }

    // 5. Invalid arguments must fail explicitly, not crash.
    go2cpp::os::ProcessOptions empty_options;
    go2cpp::os::Process invalid;
    const auto invalid_status = go2cpp::os::Process::Spawn(empty_options, &invalid);
    Check(!invalid_status.ok(), "linux: empty argv must fail");
    Check(invalid_status.error().code == go2cpp::os::ProcErrorCode::kInvalidArgument,
          "linux: empty argv must report kInvalidArgument");
    Check(!invalid.valid(), "linux: failed Spawn must leave an invalid Process");
}
#endif

}  // namespace

int main() {
    std::printf("=== os process backend contract tests ===\n");
#if defined(_WIN32)
    std::printf("[os-proc] windows pure memory helpers\n");
    CheckWindowsPureMemory();
    std::printf("[os-proc] windows process entry points\n");
    CheckWindowsProcessEntries();
    std::printf("[os-proc] windows unsupported backend\n");
    CheckWindowsUnsupportedBackend();
#else
    std::printf("[os-proc] linux real backend\n");
    CheckLinuxBackend();
#endif
    std::printf("\n[os-proc] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
