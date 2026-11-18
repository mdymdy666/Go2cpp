/**
 * @file test_lease_90s.cpp
 * @brief Acceptance: 90s without Renew fires exactly once (real wait, no scaling).
 *
 * Slow test (~90 s), ctest labels `relay;long`:
 *   ctest --test-dir .build-t4-relay -R relay_lease_90s -L long
 *
 * Assertions:
 * - not before 89 s (1 s scheduling slack);
 * - within 96 s;
 * - exactly once (count stays 1 after another second).
 *
 * ## Why a mutex + condition_variable instead of polling atomics
 *
 * The old version published `fired.fetch_add(1)` *before* `fire_ms.store()`,
 * so the main thread could observe `fired == 1` while `fire_ms` was still 0.
 * `elapsed` then became `0 - start` (a huge negative number) and a perfectly
 * normal expiry was reported as a failed `>= 89000` assertion. Here the count
 * and the timestamp live behind the same mutex and the main thread is woken
 * by the condition variable, so there is no publication-order race.
 *
 * ## Why both steady-clock and wall-clock durations are printed
 *
 * The acceptance criterion is the 90 s window on the monotonic clock
 * (`steady_clock`). On WSL2 the host time sync adjusts the wall clock:
 * measured on this machine, `/usr/bin/time` reported WALL=87.42 s for a run
 * whose steady elapsed was 90005 ms. The old report treated WALL as
 * `elapsed` and concluded "88.42 s < 89000, must be a bug". Printing both
 * keeps that misreading from happening again.
 *
 * ## Bounded waiting
 *
 * The old loop polled `SteadyNowMs() - start < 100000` with no wall-clock
 * guard and no flush. If the monotonic clock stalls (VM suspend/resume) the
 * loop never exits and stdout stays empty (fully buffered), which matches the
 * historical "hung >40 min, Sl+, zero bytes on stdout" report. This version:
 * - flushes the banner immediately;
 * - waits in 200 ms slices;
 * - bounds the wait by both steady (100 s) and wall (120 s) deadlines;
 * - prints a diagnostic if the two clocks diverge by more than 1.5 s.
 */
#include "go2cpp/relay/lease.hpp"

#include "relay_test_util.hpp"
#include "test_support.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace {

using namespace std::chrono_literals;
using go2cpp::relay::Lease;
using go2cpp::relay::test::SteadyNowMs;
using go2cpp::relay::test::WallNowMs;

constexpr std::int64_t kLeaseTimeoutMs = 90000;
constexpr std::int64_t kSteadyBudgetMs = 100000;
constexpr std::int64_t kWallBudgetMs = 120000;

/// Shared state: `fired` and `fire_ms` are only touched under `mutex`.
struct FireState {
    std::mutex mutex;
    std::condition_variable cv;
    int fired{0};
    std::int64_t fire_ms{0};
};

/// Bounded wait: returns false when either clock budget is exhausted.
bool WaitForFire(FireState& state, std::int64_t steady_deadline,
                 std::int64_t wall_deadline) {
    std::unique_lock<std::mutex> lock(state.mutex);
    while (state.fired == 0) {
        if (SteadyNowMs() >= steady_deadline || WallNowMs() >= wall_deadline) {
            return false;
        }
        // Relative wait on the monotonic clock: 200 ms slices keep the loop
        // responsive without relying on wall-clock absolute time (which can
        // jump backwards on WSL2).
        state.cv.wait_for(lock, 200ms);
    }
    return true;
}

/// Snapshot the pair under the mutex (no torn count/timestamp).
void Snapshot(FireState& state, int* fired, std::int64_t* fire_ms) {
    std::lock_guard<std::mutex> lock(state.mutex);
    *fired = state.fired;
    *fire_ms = state.fire_ms;
}

} // namespace

int main() {
    go2cpp_tests::announce("relay.lease.90s");
    // Unbuffered banner: if this run ever hangs, the last visible line still
    // tells where it stopped.
    std::fflush(stdout);
    std::fflush(stderr);

    FireState state;
    const std::int64_t start = SteadyNowMs();
    const std::int64_t wall_start = WallNowMs();
    const Lease lease(std::chrono::milliseconds(kLeaseTimeoutMs), [&state] {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.fired == 0) {
            state.fire_ms = SteadyNowMs();
        }
        ++state.fired;
        state.cv.notify_all();
    });

    const bool fired_in_time =
        WaitForFire(state, start + kSteadyBudgetMs, wall_start + kWallBudgetMs);
    int fired = 0;
    std::int64_t fire_ms = 0;
    Snapshot(state, &fired, &fire_ms);
    const std::int64_t elapsed = fired != 0 ? fire_ms - start : -1;
    const std::int64_t wall_elapsed =
        fired != 0 ? WallNowMs() - wall_start : -1;

    GO2CPP_CHECK(fired_in_time);
    GO2CPP_CHECK(fired == 1);
    if (fired == 1) {
        GO2CPP_CHECK(elapsed >= 89000); // must not fire noticeably early
        GO2CPP_CHECK(elapsed <= 96000); // must not fire noticeably late
    }

    // Exactly once: wait another second (bounded), count must not change.
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        state.cv.wait_for(lock, 1000ms);
    }
    int fired_after = 0;
    std::int64_t fire_ms_after = 0;
    Snapshot(state, &fired_after, &fire_ms_after);
    (void)fire_ms_after;
    GO2CPP_CHECK(fired_after == 1);

    std::printf(
        "relay_lease_90s_test: fired=%d steady_elapsed=%lld ms "
        "wall_elapsed=%lld ms (configured %lld ms)\n",
        fired_after, static_cast<long long>(elapsed),
        static_cast<long long>(wall_elapsed),
        static_cast<long long>(kLeaseTimeoutMs));
    if (fired == 1 && elapsed - wall_elapsed > 1500) {
        std::printf(
            "relay_lease_90s_test: note: wall clock ran %lld ms behind the "
            "monotonic clock (WSL2/VM time sync adjusts CLOCK_REALTIME; do not "
            "use WALL as elapsed)\n",
            static_cast<long long>(elapsed - wall_elapsed));
    }
    std::fflush(stdout);

    const int failures = go2cpp_tests::g_failures.load();
    if (failures != 0) {
        std::fprintf(stderr, "relay_lease_90s_test: %d checks failed\n", failures);
        return 1;
    }
    std::printf("relay_lease_90s_test: all checks passed\n");
    return 0;
}
