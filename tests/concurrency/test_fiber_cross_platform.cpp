// Cross-platform guard tests for the concurrency Fiber runtime.
//
// This file is compiled and executed on BOTH Windows and Linux. Platform
// differences are expressed with #if defined(_WIN32) inside the same
// translation unit; there is no per-platform copy of the test.
//
// Coverage (all five scenarios assert PASS/FAIL programmatically, no manual
// log inspection):
//   1. handle / private-memory reclaim for CreateFiber + DeleteFiber;
//   2. cross-thread resume semantics (native: reject on Windows, migrate on
//      Linux; asm backend: migrate on every platform);
//   3. SwitchToFiber NO-OP double signal ({nullptr,nullptr}), native Windows;
//   4. Fiber::DefaultStackSize() semantics + runtime fallback warning;
//   5. park/resume pairing and rejection of duplicate resumes.
//
// Exit code: 0 = all checks passed, 1 = at least one check failed.
//
// NOTE ON MEASUREMENT (important for future editors):
// Windows `CreateFiber` does NOT allocate a kernel handle: it returns a
// user-mode fiber data block. An experiment (200 leaked fibers) showed
// GetProcessHandleCount delta == 0 while private commit grew by ~28.4 MiB
// (about 149 KiB per leaked fiber). Therefore the authoritative leak signal
// is GetProcessMemoryInfo().PrivateUsage, not the handle count. The handle
// count is still asserted as a secondary invariant: creating/destroying 256
// fibers must not consume process handles.

#include "go2cpp/fiber.hpp"

#if defined(_WIN32)
#include "go2cpp/concurrency/detail/context_backend.hpp"
#endif

#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#include <psapi.h>
#else
#include <dirent.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

using go2cpp::Fiber;
using go2cpp::FiberState;
using go2cpp::SuspendReason;
using namespace std::chrono_literals;

// ---------------------------------------------------------------------------
// stderr capture (scenario 4 needs to prove the runtime warning was printed)
// ---------------------------------------------------------------------------

/// @brief Redirects the process stderr fd into a temporary file, then restores
///        it and returns everything captured. Used to assert that the
///        "growable fiber stack unavailable" warning is really emitted.
class StderrCapture {
public:
    ~StderrCapture() {
        if (m_active) {
            (void)finish();
        }
        if (m_file != nullptr) {
            std::fclose(m_file);
            m_file = nullptr;
            std::remove(m_path.c_str());
        }
    }

    bool begin() {
        // tmpfile() is unusable on Windows (the CRT creates it in the root
        // directory, which a normal user cannot write). Use a per-process file
        // in the current working directory instead; ctest runs in the build
        // directory, which is always writable.
        char name[64];
#if defined(_WIN32)
        std::snprintf(name, sizeof(name), "go2cpp_fiber_stderr_%lu.tmp",
                      static_cast<unsigned long>(::GetCurrentProcessId()));
#else
        std::snprintf(name, sizeof(name), "go2cpp_fiber_stderr_%ld.tmp",
                      static_cast<long>(::getpid()));
#endif
        m_path = name;
        m_file = std::fopen(m_path.c_str(), "w+b");
        if (m_file == nullptr) {
            return false;
        }
#if defined(_WIN32)
        m_saved_fd = ::_dup(::_fileno(stderr));
        if (m_saved_fd < 0 ||
            ::_dup2(::_fileno(m_file), ::_fileno(stderr)) != 0) {
            return false;
        }
#else
        m_saved_fd = ::dup(::fileno(stderr));
        if (m_saved_fd < 0 ||
            ::dup2(::fileno(m_file), ::fileno(stderr)) < 0) {
            return false;
        }
#endif
        m_active = true;
        return true;
    }

    std::string finish() {
        std::fflush(stderr);
#if defined(_WIN32)
        ::_dup2(m_saved_fd, ::_fileno(stderr));
        ::_close(m_saved_fd);
#else
        ::dup2(m_saved_fd, ::fileno(stderr));
        ::close(m_saved_fd);
#endif
        m_active = false;
        std::string text;
        if (std::fseek(m_file, 0, SEEK_END) == 0) {
            const long size = std::ftell(m_file);
            if (size > 0) {
                std::rewind(m_file);
                text.resize(static_cast<std::size_t>(size));
                const std::size_t read =
                    std::fread(text.data(), 1, text.size(), m_file);
                text.resize(read);
            }
        }
        std::fclose(m_file);
        m_file = nullptr;
        std::remove(m_path.c_str());
        return text;
    }

private:
    FILE* m_file{nullptr};
    std::string m_path;
    int m_saved_fd{-1};
    bool m_active{false};
};

bool Contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

/// @brief Returns the OS thread id as a plain integer.
/// @details std::this_thread::get_id() is not usable across a fiber
///          context switch: glibc declares pthread_self() with a
///          const attribute, so the compiler may CSE the call on both
///          sides of a switch and observe the same id on two threads.
std::uint64_t CurrentOsThreadId() {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(::GetCurrentThreadId());
#else
    return static_cast<std::uint64_t>(::syscall(SYS_gettid));
#endif
}


// ---------------------------------------------------------------------------
// resource snapshots
// ---------------------------------------------------------------------------

struct ResourceSnapshot {
    std::uint64_t handles{0};
    std::uint64_t private_bytes{0};
    std::uint64_t rss_bytes{0};
    std::uint64_t fd_count{0};
};

/// @brief Reads the OS counters used by the reclaim assertion.
/// @details Windows exposes handle table size and private commit through
///          GetProcessHandleCount / GetProcessMemoryInfo. Linux has no handle
///          table, so we approximate the same signal with the fd table size
///          (/proc/self/fd) plus resident set size (/proc/self/status VmRSS).
ResourceSnapshot TakeSnapshot() {
    ResourceSnapshot snapshot;
#if defined(_WIN32)
    DWORD handles = 0;
    if (::GetProcessHandleCount(::GetCurrentProcess(), &handles) != 0) {
        snapshot.handles = handles;
    }
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (::GetProcessMemoryInfo(
            ::GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters)) != 0) {
        snapshot.private_bytes = counters.PrivateUsage;
    }
#else
    if (FILE* status = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), status) != nullptr) {
            if (std::strncmp(line, "VmRSS:", 6) == 0) {
                unsigned long long kib = 0;
                if (std::sscanf(line + 6, "%llu", &kib) == 1) {
                    snapshot.rss_bytes = kib * 1024ULL;
                }
                break;
            }
        }
        std::fclose(status);
    }
    if (DIR* dir = ::opendir("/proc/self/fd")) {
        while (::readdir(dir) != nullptr) {
            snapshot.fd_count += 1;
        }
        ::closedir(dir);
    }
#endif
    return snapshot;
}

/// @brief Creates, resumes and destroys `count` default fibers in a loop.
void RunFiberChurn(std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        Fiber fiber([] {});
        GO2CPP_CHECK(fiber.resume());
        GO2CPP_CHECK(fiber.state() == FiberState::Completed);
    }
}

// ---------------------------------------------------------------------------
// scenario 1: handle / memory reclaim
// ---------------------------------------------------------------------------

void ScenarioResourceReclaim() {
    // Warm-up round: let the CRT/loader finish any one-time allocations so the
    // second round measures only the fiber create/destroy cost.
    RunFiberChurn(32);

    const ResourceSnapshot before = TakeSnapshot();
    constexpr std::size_t kChurn = 256;
    RunFiberChurn(kChurn);
    const ResourceSnapshot after = TakeSnapshot();


    // Tolerance rationale: the process itself may allocate/free a few loader,
    // CRT and thread-pool structures during 256 fiber round trips. Healthy
    // churn stays within a few hundred KiB; the pre-fix leak costs about
    // 149 KiB per fiber (~38 MiB for 256 fibers). 8 MiB is far above normal
    // jitter and far below the leak. In the same experiment the handle count
    // never moved, even when fibers leaked: fibers are user-mode objects, so
    // the handle assertion is a secondary invariant, not the leak detector.
    constexpr std::int64_t kHandleTolerance = 5;
    constexpr std::int64_t kMemoryTolerance = 8 * 1024 * 1024;
#if defined(_WIN32)
    const std::int64_t handle_delta =
        static_cast<std::int64_t>(after.handles) -
        static_cast<std::int64_t>(before.handles);
    const std::int64_t private_delta =
        static_cast<std::int64_t>(after.private_bytes) -
        static_cast<std::int64_t>(before.private_bytes);
    GO2CPP_CHECK(handle_delta <= kHandleTolerance);
    GO2CPP_CHECK(private_delta <= kMemoryTolerance);
    GO2CPP_CHECK(private_delta > -kMemoryTolerance);
    std::printf(
        "[reclaim] windows handles %llu -> %llu (delta %lld), "
        "private %llu -> %llu (delta %lld)\n",
        static_cast<unsigned long long>(before.handles),
        static_cast<unsigned long long>(after.handles),
        static_cast<long long>(handle_delta),
        static_cast<unsigned long long>(before.private_bytes),
        static_cast<unsigned long long>(after.private_bytes),
        static_cast<long long>(private_delta));
#else
    const std::int64_t rss_delta =
        static_cast<std::int64_t>(after.rss_bytes) -
        static_cast<std::int64_t>(before.rss_bytes);
    const std::int64_t fd_delta =
        static_cast<std::int64_t>(after.fd_count) -
        static_cast<std::int64_t>(before.fd_count);
    GO2CPP_CHECK(fd_delta <= kHandleTolerance);
    GO2CPP_CHECK(rss_delta <= kMemoryTolerance);
    GO2CPP_CHECK(rss_delta > -kMemoryTolerance);
    std::printf(
        "[reclaim] linux fds %llu -> %llu (delta %lld), "
        "rss %llu -> %llu (delta %lld)\n",
        static_cast<unsigned long long>(before.fd_count),
        static_cast<unsigned long long>(after.fd_count),
        static_cast<long long>(fd_delta),
        static_cast<unsigned long long>(before.rss_bytes),
        static_cast<unsigned long long>(after.rss_bytes),
        static_cast<long long>(rss_delta));
#endif
}

// ---------------------------------------------------------------------------
// scenario 2: cross-thread resume
// ---------------------------------------------------------------------------

void ScenarioCrossThreadResume() {
    // (a) First entry from a thread different from the creating thread is
    //     legal: the context is created on the thread that first resumes it.
    {
        std::atomic<bool> ran{false};
        std::uint64_t runner = 0;
        Fiber first_resume([&] {
            ran.store(true, std::memory_order_release);
            runner = CurrentOsThreadId();
        });
        const std::uint64_t creator = CurrentOsThreadId();
        std::thread worker([&] { GO2CPP_CHECK(first_resume.resume()); });
        GO2CPP_JOIN_WITH_WATCHDOG(worker, 5s);
        GO2CPP_CHECK(ran.load(std::memory_order_acquire));
        GO2CPP_CHECK(first_resume.state() == FiberState::Completed);
        GO2CPP_CHECK(runner != creator);
    }

    // (b) Re-resuming a fiber whose context was already created on another
    //     thread: the native Windows backend rejects it and marks the fiber
    //     Failed; the asm backend and Linux migrate the logical goroutine and
    //     complete it.
    std::uint64_t first_thread = 0;
    std::uint64_t resumed_thread = 0;
    Fiber migrating([&] {
        first_thread = CurrentOsThreadId();
        GO2CPP_CHECK(Fiber::Suspend(SuspendReason::Yield));
        resumed_thread = CurrentOsThreadId();
    });
    GO2CPP_CHECK(migrating.resume());
    GO2CPP_CHECK(migrating.state() == FiberState::Suspended);

    std::atomic<int> accepted{-1};
    std::thread other([&] {
        accepted.store(migrating.resume() ? 1 : 0,
                       std::memory_order_release);
    });
    GO2CPP_JOIN_WITH_WATCHDOG(other, 5s);

#if defined(GO2CPP_FIBER_BACKEND_ASM)
    // asm 后端的上下文是纯栈帧 + TEB 栈字段，不依赖任何线程绑定状态，
    // 所以跨线程恢复必须真的迁移过去并跑完。退化成 native 的 Failed
    // 反而说明切换路径坏了。
    GO2CPP_CHECK(accepted.load(std::memory_order_acquire) == 1);
    GO2CPP_CHECK(migrating.state() == FiberState::Completed);
    GO2CPP_CHECK(first_thread != resumed_thread);
    std::printf("[cross-thread] asm migrated fiber across threads\n");
#elif defined(_WIN32)
    // A silent NO-OP (or a crash) would make these assertions fail: the
    // reentry must publish the Failed state with a diagnostic. `resume()`'s
    // bool is not the rejection signal on this backend (the rejection travels
    // through state/failure); the value is printed for observability only.
    GO2CPP_CHECK(migrating.state() == FiberState::Failed);
    GO2CPP_CHECK(migrating.failure() != nullptr);
    std::string message;
    try {
        std::rethrow_exception(migrating.failure());
    } catch (const std::exception& error) {
        message = error.what();
    } catch (...) {
        message.clear();
    }
    GO2CPP_CHECK(Contains(message, "another thread"));
    // A rejected fiber must stay rejected, never become resumable again.
    GO2CPP_CHECK(!migrating.resume());
    GO2CPP_CHECK(migrating.state() == FiberState::Failed);
    std::printf("[cross-thread] windows rejected reentry (resume=%d): %s\n",
                accepted.load(std::memory_order_acquire), message.c_str());
#else
    GO2CPP_CHECK(accepted.load(std::memory_order_acquire) == 1);
    GO2CPP_CHECK(migrating.state() == FiberState::Completed);
    GO2CPP_CHECK(first_thread != resumed_thread);
    std::printf("[cross-thread] linux migrated fiber across threads\n");
#endif
}

// ---------------------------------------------------------------------------
// scenario 3: SwitchToFiber NO-OP double signal (native Windows backend)
// ---------------------------------------------------------------------------

#if defined(_WIN32)
// Only the null-target NO-OP is asserted here. The previous "deleted target"
// sub-case was undefined behaviour on both backends:
// - asm backend: Context is a saved frame on a FiberStack, not a CreateFiber
//   data block. Passing it to Win32 DeleteFiber makes the system parse stack
//   words as fiber fields and free them (observed 0xC0000374 heap corruption
//   and 0xC0000005);
// - native backend: SwitchToFiber to a handle that DeleteFiber already
//   released is undefined as well (MSVC fails fast with 0xC0000409).
// Neither is a runtime contract worth asserting, so the scenario keeps the one
// safe observable: a null target never switches and reports an empty Transfer.
void ScenarioSwitchNoOpDoubleSignal() {
    using go2cpp::detail::JumpContext;

    int sentinel = 7;
    const go2cpp::detail::Transfer null_transfer =
        JumpContext(nullptr, &sentinel);
    GO2CPP_CHECK(null_transfer.context == nullptr);
    GO2CPP_CHECK(null_transfer.data == nullptr);
    std::printf("[switch-noop] null target reports {nullptr,nullptr}\n");
}
#else
void ScenarioSwitchNoOpDoubleSignal() {
    // The double-signal guard exists only in the Windows backend: the Linux
    // assembly switch has no "silently did nothing" state to observe. Skipping
    // is explicit, not a silent pass.
    std::printf(
        "[SKIP] SwitchToFiber NO-OP double signal is Windows-only\n");
}
#endif

// ---------------------------------------------------------------------------
// scenario 4: DefaultStackSize semantics + runtime warning
// ---------------------------------------------------------------------------

void ScenarioDefaultStackSemantics() {
    StderrCapture capture;
    const bool capturing = capture.begin();
    GO2CPP_CHECK(capturing);

    bool growable_in_body = false;
    std::size_t usable_in_body = 0;
    std::size_t reserve_in_body = 0;
    {
        Fiber fiber([&] {
            const auto snapshot = Fiber::Current()->debug_stack();
            growable_in_body = snapshot.growable;
            usable_in_body = snapshot.usable_bytes;
            reserve_in_body = snapshot.reserve_bytes;
        });
        GO2CPP_CHECK(fiber.stack_size() == Fiber::DefaultStackSize());
        GO2CPP_CHECK(fiber.resume());
        GO2CPP_CHECK(fiber.state() == FiberState::Completed);
    }

    // A fiber that explicitly disables growth must stay a fixed 128 KiB stack
    // on every platform and must not print another fallback warning.
    bool fixed_growable = true;
    std::size_t fixed_usable = 0;
    {
        Fiber fixed([] {},
                    Fiber::DefaultStackSize(),
                    Fiber::DefaultStackReserveSize(),
                    false);
        GO2CPP_CHECK(fixed.resume());
        GO2CPP_CHECK(fixed.state() == FiberState::Completed);
        // Read the stack geometry from inside a second fixed fiber body so
        // debug_stack() reports has_stack=true.
        Fiber probe([&] {
            const auto snapshot = Fiber::Current()->debug_stack();
            fixed_growable = snapshot.growable;
            fixed_usable = snapshot.usable_bytes;
        },
                    Fiber::DefaultStackSize(),
                    Fiber::DefaultStackReserveSize(),
                    false);
        GO2CPP_CHECK(probe.resume());
    }

    const std::string output = capturing ? capture.finish() : std::string();
    const bool warned = Contains(output, "growable fiber stack unavailable");
    GO2CPP_CHECK(!fixed_growable);
    GO2CPP_CHECK(fixed_usable == Fiber::DefaultStackSize());

#if defined(_WIN32)
    // Windows has no SIGSEGV-backed growth: the default constructor must
    // print the fallback warning exactly because the user asked for growth.
    GO2CPP_CHECK(warned);
    GO2CPP_CHECK(
        Contains(output, "platform has no SIGSEGV-backed stack growth"));
    GO2CPP_CHECK(!growable_in_body);
    GO2CPP_CHECK(usable_in_body == Fiber::DefaultStackSize());
    GO2CPP_CHECK(reserve_in_body <= usable_in_body);
    std::printf("[stack] windows fixed 128KiB + fallback warning captured\n");
#else
    const char* growable_env = std::getenv("GO2CPP_GROWABLE_STACK");
    const bool env_disabled =
        growable_env != nullptr && std::strcmp(growable_env, "0") == 0;
    if (env_disabled) {
        // Environment explicitly disabled growth: silent fixed fallback.
        GO2CPP_CHECK(!warned);
        GO2CPP_CHECK(!growable_in_body);
        GO2CPP_CHECK(usable_in_body == Fiber::DefaultStackSize());
    } else {
        // Native backend: growth is available, so no warning may be printed
        // and the stack must expose the 8 MiB reserve with 128 KiB committed.
        GO2CPP_CHECK(!warned);
        GO2CPP_CHECK(growable_in_body);
        GO2CPP_CHECK(usable_in_body == Fiber::DefaultStackSize());
        GO2CPP_CHECK(reserve_in_body >= Fiber::DefaultStackReserveSize());
    }
    std::printf(
        "[stack] linux growable=%d usable=%zu reserve=%zu warned=%d\n",
        growable_in_body ? 1 : 0, usable_in_body, reserve_in_body,
        warned ? 1 : 0);
#endif
}

// ---------------------------------------------------------------------------
// scenario 5: park/resume pairing and duplicate-resume rejection
// ---------------------------------------------------------------------------

void ScenarioParkResumePairs() {
    constexpr int kRounds = 40;
    int checkpoint = 0;
    Fiber parked([&] {
        for (int round = 0; round < kRounds; ++round) {
            GO2CPP_CHECK(Fiber::Suspend(SuspendReason::Park));
            checkpoint += 1;
        }
    });

    // Initial resume enters the body and parks at the first checkpoint.
    GO2CPP_CHECK(parked.resume());
    GO2CPP_CHECK(checkpoint == 0);
    GO2CPP_CHECK(parked.state() == FiberState::Suspended);
    GO2CPP_CHECK(parked.suspend_reason() == SuspendReason::Park);

    for (int round = 0; round < kRounds; ++round) {
        GO2CPP_CHECK(parked.resume());
        // Exactly one checkpoint per resume: a duplicated wake-up would make
        // this number jump and would silently drop a park/resume pair.
        GO2CPP_CHECK(checkpoint == round + 1);
        if (round + 1 < kRounds) {
            GO2CPP_CHECK(parked.state() == FiberState::Suspended);
            GO2CPP_CHECK(parked.suspend_reason() == SuspendReason::Park);
        } else {
            GO2CPP_CHECK(parked.state() == FiberState::Completed);
        }
    }
    GO2CPP_CHECK(checkpoint == kRounds);
    // Completed fibers reject every further resume and keep their state.
    GO2CPP_CHECK(!parked.resume());
    GO2CPP_CHECK(checkpoint == kRounds);
    GO2CPP_CHECK(parked.state() == FiberState::Completed);

    // Failed fibers must also reject resumption instead of re-entering a dead
    // context.
    Fiber failing([] { throw std::runtime_error("intentional failure"); });
    GO2CPP_CHECK(failing.resume());
    GO2CPP_CHECK(failing.state() == FiberState::Failed);
    GO2CPP_CHECK(!failing.resume());
    GO2CPP_CHECK(failing.state() == FiberState::Failed);

    // A concurrent resume while the fiber is Running must be rejected; the
    // running body keeps executing and completes normally afterwards.
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    Fiber running([&] {
        entered.store(true, std::memory_order_release);
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (!release.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        GO2CPP_CHECK(release.load(std::memory_order_acquire));
    });
    std::thread owner([&] { GO2CPP_CHECK(running.resume()); });
    GO2CPP_REQUIRE_EVENTUALLY(entered.load(std::memory_order_acquire), 5s);
    GO2CPP_CHECK(!running.resume());
    GO2CPP_CHECK(running.state() == FiberState::Running);
    release.store(true, std::memory_order_release);
    GO2CPP_JOIN_WITH_WATCHDOG(owner, 10s);
    GO2CPP_CHECK(running.state() == FiberState::Completed);
    std::printf("[park/resume] %d pairs, duplicate resumes rejected\n",
                kRounds);
}

}  // namespace

int main() {
    go2cpp_tests::announce(
        "fiber cross-platform reclaim / binding / noop / stack / park");

    // Ordered: the stack warning is emitted once per process, so it must run
    // before any other scenario creates a fiber.
    ScenarioDefaultStackSemantics();
    ScenarioResourceReclaim();
    ScenarioCrossThreadResume();
    ScenarioSwitchNoOpDoubleSignal();
    ScenarioParkResumePairs();

    const int failures = go2cpp_tests::g_failures.load();
    if (failures == 0) {
        std::printf("[PASS] fiber cross-platform tests\n");
        return 0;
    }
    std::printf("[FAIL] fiber cross-platform tests: %d check(s) failed\n",
                failures);
    return 1;
}
