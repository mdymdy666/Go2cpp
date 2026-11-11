// Cross-platform contract tests for go2cpp::os process backend.
//
// Linux: the real POSIX backend must spawn, wait and kill a child process.
// Windows: DefaultProcessBackend() must return a NON-NULL backend whose every
// operation fails explicitly with kUnsupported + ENOSYS (never nullptr, never
// a silent success, never a link error).
//
// NOTE: this file is ASCII-only on purpose (see project rule for new tests).
#include "go2cpp/os/error_bridge.hpp"
#include "go2cpp/os/proc.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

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

#if defined(_WIN32)
void CheckWindowsUnsupportedBackend() {
    const auto backend = go2cpp::os::DefaultProcessBackend();
    // The single most important assertion of this file: a null backend would
    // crash callers instead of returning an error.
    Check(backend != nullptr, "windows: DefaultProcessBackend must not be null");

    go2cpp::os::ProcessOptions options;
    options.argv = {"cmd.exe", "/c", "echo hi"};
    const auto spawned = backend->Spawn(options);
    Check(!spawned.ok(), "windows: Spawn must fail explicitly");
    Check(spawned.error().code == go2cpp::os::ProcErrorCode::kUnsupported,
          "windows: Spawn must report kUnsupported");
    Check(spawned.error().system_error == ENOSYS,
          "windows: Spawn must carry ENOSYS");
    CheckBridged(go2cpp::os::ToErrorPtr(spawned.error()), "kUnsupported",
                 "windows: Spawn error must bridge to kPlatformUnsupported");

    const auto waited = backend->Wait(4242, std::chrono::milliseconds(0));
    Check(!waited.ok(), "windows: Wait must fail explicitly");
    Check(waited.error().code == go2cpp::os::ProcErrorCode::kUnsupported,
          "windows: Wait must report kUnsupported");
    Check(waited.error().system_error == ENOSYS, "windows: Wait must carry ENOSYS");

    const auto killed = backend->Kill(4242, 9);
    Check(!killed.ok(), "windows: Kill must fail explicitly");
    Check(killed.error().code == go2cpp::os::ProcErrorCode::kUnsupported,
          "windows: Kill must report kUnsupported");
    Check(killed.error().system_error == ENOSYS, "windows: Kill must carry ENOSYS");

    const auto queried = backend->Query(4242);
    Check(!queried.ok(), "windows: Query must fail explicitly");
    Check(queried.error().code == go2cpp::os::ProcErrorCode::kUnsupported,
          "windows: Query must report kUnsupported");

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
    std::printf("[os-proc] windows unsupported backend\n");
    CheckWindowsUnsupportedBackend();
#else
    std::printf("[os-proc] linux real backend\n");
    CheckLinuxBackend();
#endif
    std::printf("\n[os-proc] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
