/**
 * @file test_replay_sink_lifetime.cpp
 * @brief P2-09 #2 regression: replay sink uninstall vs in-flight callback.
 *
 * ## Defect
 *
 * `RecordResourceEvent()` loads the sink pointer and then calls it on the
 * producing thread. Before the fix `SetResourceReplaySink(nullptr, nullptr)`
 * only cleared the pointer and returned; the event thread could still be
 * between "sink observed" and "callback invoked" (or inside the callback), so
 * `replay::Recorder` could be destroyed while its `Write()` was running -- a
 * use-after-free on the `user` pointer.
 *
 * The fix registers an in-flight counter before the second sink load. The
 * uninstall path clears the sink, waits for the counter to drain, and only
 * then clears `user`. Therefore, once uninstall returns, no callback can
 * enter and the caller may destroy the `user` object (e.g. Recorder).
 *
 * ## Coverage
 *
 * 1. deterministic: a blocking callback proves uninstall waits for it
 *    (elapsed time plus "callback already finished" after uninstall);
 * 2. deterministic: no callback enters after uninstall returns;
 * 3. deterministic: reinstalling delivers the new `user`, not the old one;
 * 4. stress: 4 event threads + 200 install/uninstall rounds where a
 *    heap-allocated recorder-like owner is destroyed while callbacks are
 *    running. ASan builds turn the UAF into a hard error.
 *
 * This file is ASCII-only on purpose (log / console portability).
 */

#include "go2cpp/debug/debug_resources.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

using go2cpp::debug::DebugConfig;
using go2cpp::debug::RecordResourceEvent;
using go2cpp::debug::ResourceEventRecord;
using go2cpp::debug::ResourceReplaySink;
using go2cpp::debug::ResourceResult;
using go2cpp::debug::SchedEventCode;
using go2cpp::debug::SetResourceReplaySink;

/// Global counters shared by the recorder-like stress sink.
std::atomic<std::uint64_t> g_callbacks{0};
std::atomic<std::uint64_t> g_bad_magic{0};
std::atomic<std::uint64_t> g_null_user{0};

ResourceEventRecord MakeEvent() {
    ResourceEventRecord event;
    event.code = SchedEventCode::kMutexLock;
    event.actor_gid = 1;
    event.result = ResourceResult::kOk;
    return event;
}

// ---------------------------------------------------------------------------
// Scenario 1: uninstall must wait for an in-flight callback.
// ---------------------------------------------------------------------------

struct BlockingState {
    std::atomic<bool> entered{false};
    std::atomic<bool> finished{false};
};

void BlockingSink(void* user, const ResourceEventRecord&) noexcept {
    auto* state = static_cast<BlockingState*>(user);
    state->entered.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    state->finished.store(true, std::memory_order_release);
}

void TestUninstallWaitsForInflightCallback() {
    go2cpp_tests::announce(
        "replay sink uninstall waits for in-flight callback");
    BlockingState state;
    SetResourceReplaySink(&BlockingSink, &state);

    std::thread producer([] { RecordResourceEvent(MakeEvent()); });
    GO2CPP_REQUIRE_EVENTUALLY(state.entered.load(std::memory_order_acquire),
                              10s);

    const auto start = std::chrono::steady_clock::now();
    SetResourceReplaySink(nullptr, nullptr);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    // The callback sleeps 60 ms. A correct uninstall returns only after it is
    // done: at least 20 ms have elapsed (slow polling margin) and `finished`
    // is already visible. A broken uninstall returns in ~0 ms with
    // `finished == false`.
    GO2CPP_CHECK(elapsed >= std::chrono::milliseconds(20));
    GO2CPP_CHECK(state.finished.load(std::memory_order_acquire));

    GO2CPP_JOIN_WITH_WATCHDOG(producer, 30s);
}

// ---------------------------------------------------------------------------
// Scenario 2: no callback enters after uninstall returns.
// ---------------------------------------------------------------------------

struct CountingState {
    std::atomic<std::uint64_t> calls{0};
};

void CountingSink(void* user, const ResourceEventRecord&) noexcept {
    auto* state = static_cast<CountingState*>(user);
    state->calls.fetch_add(1, std::memory_order_relaxed);
}

void TestNoCallbackAfterUninstall() {
    go2cpp_tests::announce(
        "replay sink: no callback after uninstall returns");
    CountingState state;
    SetResourceReplaySink(&CountingSink, &state);
    RecordResourceEvent(MakeEvent());
    GO2CPP_CHECK(state.calls.load(std::memory_order_relaxed) == 1);

    SetResourceReplaySink(nullptr, nullptr);
    const std::uint64_t after_uninstall =
        state.calls.load(std::memory_order_relaxed);
    for (int i = 0; i < 200; ++i) {
        RecordResourceEvent(MakeEvent());
    }
    GO2CPP_CHECK(state.calls.load(std::memory_order_relaxed) ==
                 after_uninstall);
}

// ---------------------------------------------------------------------------
// Scenario 3: reinstall must deliver the new user pointer.
// ---------------------------------------------------------------------------

void TestReinstallDeliversNewUser() {
    go2cpp_tests::announce(
        "replay sink: reinstall delivers the new user pointer");
    CountingState first;
    CountingState second;
    SetResourceReplaySink(&CountingSink, &first);
    RecordResourceEvent(MakeEvent());
    RecordResourceEvent(MakeEvent());
    SetResourceReplaySink(nullptr, nullptr);
    GO2CPP_CHECK(first.calls.load(std::memory_order_relaxed) == 2);

    SetResourceReplaySink(&CountingSink, &second);
    RecordResourceEvent(MakeEvent());
    SetResourceReplaySink(nullptr, nullptr);
    GO2CPP_CHECK(second.calls.load(std::memory_order_relaxed) == 1);
    GO2CPP_CHECK(first.calls.load(std::memory_order_relaxed) == 2);
}

// ---------------------------------------------------------------------------
// Scenario 4: install/uninstall churn with concurrent event threads.
// ---------------------------------------------------------------------------

constexpr std::uint64_t kRecorderMagic = 0x5245434F52445231ULL;  // "RECORDR1"

/// Minimal Recorder stand-in: installs itself on construction and uninstalls in
/// the destructor. The magic word plus the delayed read make a use-after-free
/// visible (ASan) and detectable (bad-magic counter).
class FakeRecorder {
public:
    FakeRecorder() {
        magic_.store(kRecorderMagic, std::memory_order_relaxed);
        SetResourceReplaySink(&FakeRecorder::OnEvent, this);
    }

    ~FakeRecorder() {
        // Uninstall waits for in-flight callbacks; after it returns this
        // object must never be touched by a callback again.
        SetResourceReplaySink(nullptr, nullptr);
        magic_.store(0, std::memory_order_relaxed);
    }

    FakeRecorder(const FakeRecorder&) = delete;
    FakeRecorder& operator=(const FakeRecorder&) = delete;

    std::uint64_t calls() const {
        return calls_.load(std::memory_order_relaxed);
    }

    static void OnEvent(void* user, const ResourceEventRecord&) noexcept {
        auto* self = static_cast<FakeRecorder*>(user);
        if (self == nullptr) {
            g_null_user.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        // Widen the callback window. Without the uninstall wait the owner is
        // freed while this thread is still inside the callback, so the magic
        // read below trips ASan or the bad-magic counter.
        std::this_thread::sleep_for(std::chrono::microseconds(500));
        if (self->magic_.load(std::memory_order_relaxed) != kRecorderMagic) {
            self->bad_magic_.fetch_add(1, std::memory_order_relaxed);
            g_bad_magic.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        self->calls_.fetch_add(1, std::memory_order_relaxed);
        g_callbacks.fetch_add(1, std::memory_order_relaxed);
    }

private:
    std::atomic<std::uint64_t> magic_{0};
    std::atomic<std::uint64_t> calls_{0};
    std::atomic<std::uint64_t> bad_magic_{0};
};

void TestInstallUninstallStress() {
    go2cpp_tests::announce(
        "replay sink: install/uninstall churn with event threads");
    std::atomic<bool> stop{false};
    constexpr int kProducers = 4;
    std::vector<std::thread> producers;
    producers.reserve(kProducers);
    for (int i = 0; i < kProducers; ++i) {
        producers.emplace_back([&stop] {
            while (!stop.load(std::memory_order_acquire)) {
                RecordResourceEvent(MakeEvent());
                // Yield the CPU *and* the replay-record mutex between events.
                // `yield()` alone is not enough on Windows: the 500us callback
                // window is rounded up to the 15.6ms timer tick, and four
                // producers that immediately re-acquire the non-fair lock can
                // starve the main thread for hundreds of ms per round (60
                // rounds -> ctest 120s timeout). A real 1ms sleep still keeps
                // ~1k events/s per producer on Linux (enough churn) while
                // giving install/uninstall a bounded wait on both platforms.
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }

    constexpr int kRounds = 60;
    for (int round = 0; round < kRounds; ++round) {
        auto recorder = std::make_unique<FakeRecorder>();
        for (int i = 0; i < 4; ++i) {
            RecordResourceEvent(MakeEvent());
        }
        (void)recorder->calls();
        recorder.reset();  // uninstall + wait; the owner is freed here
        // Events produced right after the owner is gone: a stale callback would
        // read freed memory or a cleared user pointer.
        for (int i = 0; i < 4; ++i) {
            RecordResourceEvent(MakeEvent());
        }
    }

    stop.store(true, std::memory_order_release);
    for (std::thread& producer : producers) {
        GO2CPP_JOIN_WITH_WATCHDOG(producer, 30s);
    }

    GO2CPP_CHECK(g_null_user.load(std::memory_order_relaxed) == 0);
    GO2CPP_CHECK(g_bad_magic.load(std::memory_order_relaxed) == 0);
    GO2CPP_CHECK(g_callbacks.load(std::memory_order_relaxed) > 0);
}

}  // namespace

int main() {
    // CI runs the exe with stdout redirected to a pipe/file, where the CRT
    // buffers until exit; a watchdog abort or a hang then leaves no trace of
    // which scenario was running. Disable buffering so the per-scenario
    // timing lines are visible while the process is still alive.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::cout << std::unitbuf;
    // Force every debug category on: environment variables may disable the
    // primitives category, which would drop the recorded events.
    DebugConfig::Set(DebugConfig{});
    // The churn path does not need stack samples; stretch the sampling period
    // so backtrace() does not dominate the runtime.
    go2cpp::debug::SetDebugResourceCaptureSampleEvery(4096, 4096);

    const auto run = [](const char* name, void (*test)()) {
        const auto start = std::chrono::steady_clock::now();
        test();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
        std::printf("[replay-sink-lifetime] %s: %lld ms\n", name,
                    static_cast<long long>(ms));
    };
    run("scenario1-uninstall-wait", &TestUninstallWaitsForInflightCallback);
    run("scenario2-no-callback-after", &TestNoCallbackAfterUninstall);
    run("scenario3-reinstall-user", &TestReinstallDeliversNewUser);
    run("scenario4-churn-stress", &TestInstallUninstallStress);
    const int failures =
        go2cpp_tests::g_failures.load(std::memory_order_relaxed);
    std::printf(
        "[replay-sink-lifetime] failures=%d callbacks=%llu bad_magic=%llu "
        "null_user=%llu\n",
        failures,
        static_cast<unsigned long long>(
            g_callbacks.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_bad_magic.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(
            g_null_user.load(std::memory_order_relaxed)));
    return failures == 0 ? 0 : 1;
}
