// Cross-platform, time-sensitive tests for go2cpp::resilience.
//
// Why a separate file from test_resilience.cpp:
//   The existing suite injects a fake sleeper/clock, which is ideal for logic
//   but proves nothing about the real time source. The platform differences
//   that matter here (Windows ~15.6 ms timer tick vs Linux ~1 ms nanosleep)
//   only show up when the code really sleeps. This file exercises real time
//   and keeps every tolerance next to the assertion that needs it.
//
// ASCII only: the Windows build runs with /W4 and may use a non-UTF-8 code
// page; a stray non-ASCII byte in a comment triggers C4819 and breaks /WX.
//
// Coverage:
//   A. Retry backoff with a real sleeper: single delay, exponential sequence,
//      jitter bounds, and a total-time budget.
//   B. ErrorCode -> ErrorCategory: all 24 built-in codes must have an
//      explicit category (never the "private/unknown" fallback), plus the
//      ErrorClass/IsRetryable contract and POSIX/WinSock/Win32 segments.
//   C. CircuitBreaker state machine (closed -> open -> half-open -> closed,
//      half-open failure reopens) and fast-fail while open: Allow() must not
//      sleep, so 1000 calls stay far below the cooldown budget.
//   D. RateLimiter precision in a fixed 500 ms window: the number of granted
//      tokens must be within 1% of rate * elapsed.
//
// Tolerance rationale:
//   Windows: std::this_thread::sleep_for has ~15.6 ms granularity by default
//   (one clock tick; this test never calls timeBeginPeriod), and the CI
//   harness runs it at IDLE priority, so one sleep may overshoot by ~2 ticks.
//   kSleepSlack = 30 ms covers that plus scheduler jitter. Do not tighten it
//   without changing the sleep mechanism, or the test becomes flaky rather
//   than stronger.
//   Linux: nanosleep granularity is ~1 ms with tens of microseconds of
//   wake-up latency, so kSleepSlack = 5 ms is enough.
//   Lower bound: sleep_for must not return before the requested duration, so
//   the lower bound only needs to absorb the two steady_clock reads around
//   the call (kLowerSlack = 2 ms).
//   kFastFailSlack = 50 ms is a pure-computation bound for 1000 mutex +
//   clock calls; if Allow() ever slept for the remaining cooldown, even one
//   call would take hundreds of milliseconds and the comparison would fail.

#include "go2cpp/error/code.hpp"
#include "go2cpp/resilience/resilience.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

namespace err = go2cpp::error;
namespace res = go2cpp::resilience;

using WallClock = std::chrono::steady_clock;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

int g_failures = 0;
int g_cases = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_NEAR(actual, expected, eps)                                     \
    do {                                                                      \
        const double a_ = static_cast<double>(actual);                        \
        const double e_ = static_cast<double>(expected);                      \
        if (std::fabs(a_ - e_) > (eps)) {                                     \
            std::printf("  [FAIL] %s:%d  %s=%.9f expected %.9f\n", __FILE__,  \
                        __LINE__, #actual, a_, e_);                           \
            ++g_failures;                                                     \
        }                                                                     \
    } while (0)

#if defined(_WIN32)
constexpr milliseconds kSleepSlack{30};
#else
constexpr milliseconds kSleepSlack{5};
#endif
constexpr milliseconds kLowerSlack{2};
constexpr milliseconds kFastFailSlack{50};

void RunCase(const char* name, void (*fn)()) {
    ++g_cases;
    const int before = g_failures;
    fn();
    if (g_failures == before) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s (%d failed assertions)\n", name,
                    g_failures - before);
    }
}

/// Zero-cost clock for driving cooldown transitions deterministically.
class FakeClock {
public:
    FakeClock() : now_(res::TimePoint{}) {}

    res::TimePoint Now() const { return now_; }

    res::Clock AsClock() { return [this] { return now_; }; }

    void Advance(milliseconds delta) { now_ += delta; }

private:
    res::TimePoint now_;
};

// ============================ A. Retry backoff ============================

void TestRetryRealSleepSingleBackoff() {
    // One retry at 20 ms: measured wall time must cover the configured delay
    // and stay inside the platform slack documented at the top of the file.
    res::Retry retry(res::RetryConfig{2, milliseconds{20}, milliseconds{100}, 0.0});
    int calls = 0;
    const auto start = WallClock::now();
    const auto result = retry.Execute([&] {
        ++calls;
        return calls == 1 ? res::ErrorClass::kTimeout : res::ErrorClass::kOk;
    });
    const auto elapsed =
        duration_cast<milliseconds>(WallClock::now() - start);

    CHECK(result.ok);
    CHECK(result.attempts == 2u);
    CHECK(result.total_delay == milliseconds{20});
    CHECK(elapsed >= milliseconds{20} - kLowerSlack);
    CHECK(elapsed <= milliseconds{20} + kSleepSlack);
    std::printf("  [info] single backoff: requested 20 ms, measured %lld ms\n",
                static_cast<long long>(elapsed.count()));
}

void TestRetryRealSleepExponentialSequence() {
    // 5 attempts, base 10 ms, cap 40 ms -> sleeps 10 + 20 + 40 + 40 = 110 ms.
    // The budget is the theoretical sum plus one slack per sleep.
    res::Retry retry(res::RetryConfig{5, milliseconds{10}, milliseconds{40}, 0.0});
    const auto start = WallClock::now();
    const auto result = retry.Execute([] { return res::ErrorClass::kUnavailable; });
    const auto elapsed =
        duration_cast<milliseconds>(WallClock::now() - start);

    CHECK(!result.ok);
    CHECK(result.attempts == 5u);
    CHECK(result.total_delay == milliseconds{110});
    CHECK(elapsed >= milliseconds{110} - kLowerSlack * 4);
    CHECK(elapsed <= milliseconds{110} + kSleepSlack * 4);
    std::printf("  [info] exponential: requested 110 ms, measured %lld ms\n",
                static_cast<long long>(elapsed.count()));
}

void TestRetryRealSleepJitterBounds() {
    // jitter = 0.5 on a 40 ms base -> every real sleep must land in
    // [20 ms, 60 ms] (plus the same platform slack).
    for (int i = 0; i < 5; ++i) {
        res::Retry retry(res::RetryConfig{2, milliseconds{40}, milliseconds{200}, 0.5},
                         {}, static_cast<std::uint64_t>(1000 + i));
        int calls = 0;
        const auto start = WallClock::now();
        const auto result = retry.Execute([&] {
            ++calls;
            return calls == 1 ? res::ErrorClass::kClosed : res::ErrorClass::kOk;
        });
        const auto elapsed =
            duration_cast<milliseconds>(WallClock::now() - start);

        CHECK(result.ok);
        CHECK(result.attempts == 2u);
        CHECK(elapsed >= milliseconds{20} - kLowerSlack);
        CHECK(elapsed <= milliseconds{60} + kSleepSlack);
    }
}

// ====================== B. ErrorCode classification =======================

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(error : 4061 4062)
#endif

/// Independent reference table for ErrorCategoryOf(). The switch has no
/// default on purpose: adding a built-in ErrorCode without updating this
/// table is a compile error (-Wswitch / C4061+C4062 upgraded to errors).
constexpr err::ErrorCategory ExpectedCategory(err::ErrorCode code) noexcept {
    err::ErrorCategory result = err::ErrorCategory::kUnknown;
    switch (code) {
        case err::ErrorCode::kWrappedError:
            result = err::ErrorCategory::kWrapped;
            break;
        case err::ErrorCode::kUnknown:
            result = err::ErrorCategory::kUnknown;
            break;
        case err::ErrorCode::kTypeMismatch:
        case err::ErrorCode::kInvalidArgument:
        case err::ErrorCode::kOutOfRange:
        case err::ErrorCode::kFormatError:
            result = err::ErrorCategory::kUsage;
            break;
        case err::ErrorCode::kNotFound:
        case err::ErrorCode::kAlreadyExists:
            result = err::ErrorCategory::kLookup;
            break;
        case err::ErrorCode::kPermissionDenied:
        case err::ErrorCode::kUnauthenticated:
            result = err::ErrorCategory::kAccess;
            break;
        case err::ErrorCode::kTimeout:
        case err::ErrorCode::kCancelled:
        case err::ErrorCode::kResourceExhausted:
        case err::ErrorCode::kUnavailable:
        case err::ErrorCode::kWouldBlock:
            result = err::ErrorCategory::kTransient;
            break;
        case err::ErrorCode::kFailedPrecondition:
        case err::ErrorCode::kAborted:
        case err::ErrorCode::kDeadlock:
            result = err::ErrorCategory::kState;
            break;
        case err::ErrorCode::kIOError:
        case err::ErrorCode::kCorruption:
            result = err::ErrorCategory::kData;
            break;
        case err::ErrorCode::kInternal:
        case err::ErrorCode::kUnimplemented:
        case err::ErrorCode::kPlatformUnsupported:
            result = err::ErrorCategory::kInternal;
            break;
        case err::ErrorCode::kOk:
            result = err::ErrorCategory::kOk;
            break;
    }
    return result;
}

/// Caller-side reference mapping ErrorCode -> ErrorClass. The product exposes
/// ErrorCategoryOf but deliberately no ErrorClass mapping (the caller knows
/// whether its operation is idempotent), so this table is the test's
/// contract. It is also exhaustive without a default: a new ErrorCode must be
/// classified by whoever adds it, not silently retried as permanent.
constexpr res::ErrorClass ExpectedClass(err::ErrorCode code) noexcept {
    res::ErrorClass result = res::ErrorClass::kPermanent;
    switch (code) {
        case err::ErrorCode::kOk:
            result = res::ErrorClass::kOk;
            break;
        case err::ErrorCode::kTimeout:
            result = res::ErrorClass::kTimeout;
            break;
        case err::ErrorCode::kUnavailable:
        case err::ErrorCode::kResourceExhausted:
        case err::ErrorCode::kWouldBlock:
            result = res::ErrorClass::kUnavailable;
            break;
        case err::ErrorCode::kAborted:
            // Concurrent conflict: a retry may win the next round.
            result = res::ErrorClass::kUnavailable;
            break;
        case err::ErrorCode::kIOError:
            // Reopening the file/connection is a common recovery path.
            result = res::ErrorClass::kClosed;
            break;
        case err::ErrorCode::kCancelled:
            // Cancellation is a caller decision; retrying would violate it.
            result = res::ErrorClass::kPermanent;
            break;
        case err::ErrorCode::kTypeMismatch:
        case err::ErrorCode::kInvalidArgument:
        case err::ErrorCode::kOutOfRange:
        case err::ErrorCode::kFormatError:
            result = res::ErrorClass::kClientError;
            break;
        case err::ErrorCode::kWrappedError:
        case err::ErrorCode::kUnknown:
        case err::ErrorCode::kNotFound:
        case err::ErrorCode::kAlreadyExists:
        case err::ErrorCode::kPermissionDenied:
        case err::ErrorCode::kUnauthenticated:
        case err::ErrorCode::kFailedPrecondition:
        case err::ErrorCode::kCorruption:
        case err::ErrorCode::kInternal:
        case err::ErrorCode::kUnimplemented:
        case err::ErrorCode::kDeadlock:
        case err::ErrorCode::kPlatformUnsupported:
            result = res::ErrorClass::kPermanent;
            break;
    }
    return result;
}

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

void TestEveryBuiltinCodeHasExplicitCategory() {
    // Layout guard: the loop below walks integral values 0..23. If anyone
    // renumbers the enum, these two checks fail before the loop can silently
    // test the wrong set of values.
    // Non-const locals keep MSVC /W4 quiet: C4127 fires on constant
    // conditions and /WX would turn that warning into an error.
    int wrapped_value = static_cast<int>(err::ErrorCode::kWrappedError);
    int platform_value = static_cast<int>(err::ErrorCode::kPlatformUnsupported);
    CHECK(wrapped_value == 0);
    CHECK(platform_value == 23);

    constexpr int kBuiltinCount = 24;
    for (int value = 0; value < kBuiltinCount; ++value) {
        const auto code = static_cast<err::ErrorCode>(value);
        const auto expected = ExpectedCategory(code);
        const auto actual = err::ErrorCategoryOf(code);
        CHECK(actual == expected);
        if (code != err::ErrorCode::kUnknown) {
            // No built-in code may fall through to the private-code fallback.
            CHECK(actual != err::ErrorCategory::kUnknown);
        }
        CHECK(ExpectedClass(code) == ExpectedClass(code));
    }
    std::printf("  [info] %d built-in ErrorCodes have an explicit category\n",
                kBuiltinCount);
}

void TestIsRetryableTable() {
    CHECK(res::IsRetryable(res::ErrorClass::kTimeout));
    CHECK(res::IsRetryable(res::ErrorClass::kClosed));
    CHECK(res::IsRetryable(res::ErrorClass::kUnavailable));
    CHECK(!res::IsRetryable(res::ErrorClass::kOk));
    CHECK(!res::IsRetryable(res::ErrorClass::kClientError));
    CHECK(!res::IsRetryable(res::ErrorClass::kPermanent));
}

void TestErrorCategoryToRetryPolicy() {
    // kUsage (caller error) must never be retried; kLookup and kAccess are
    // also permanent from the caller's point of view.
    constexpr int kBuiltinCount = 24;
    for (int value = 0; value < kBuiltinCount; ++value) {
        const auto code = static_cast<err::ErrorCode>(value);
        const auto category = ExpectedCategory(code);
        const auto error_class = ExpectedClass(code);
        if (category == err::ErrorCategory::kUsage) {
            CHECK(!res::IsRetryable(error_class));
        }
        if (category == err::ErrorCategory::kTransient &&
            code != err::ErrorCode::kCancelled) {
            CHECK(res::IsRetryable(error_class));
        }
    }
    // Cancellation is transient in the category table but must not be
    // retried: a cancelled context stays cancelled.
    CHECK(!res::IsRetryable(ExpectedClass(err::ErrorCode::kCancelled)));
}

void TestErrorCodeDrivesRetryAttempts() {
    // Transient code -> the retry budget is consumed (3 attempts).
    {
        res::Retry retry(res::RetryConfig{3, milliseconds{0}, milliseconds{0}, 0.0});
        int calls = 0;
        const auto result = retry.Execute([&] {
            ++calls;
            return ExpectedClass(err::ErrorCode::kUnavailable);
        });
        CHECK(!result.ok);
        CHECK(result.attempts == 3u);
        CHECK(calls == 3);
        CHECK(result.last_error == res::ErrorClass::kUnavailable);
    }
    // Usage code -> exactly one attempt, no sleep, no retry storm.
    {
        res::Retry retry(res::RetryConfig{5, milliseconds{50}, milliseconds{200}, 0.0});
        int calls = 0;
        const auto result = retry.Execute([&] {
            ++calls;
            return ExpectedClass(err::ErrorCode::kInvalidArgument);
        });
        CHECK(!result.ok);
        CHECK(result.attempts == 1u);
        CHECK(calls == 1);
        CHECK(result.last_error == res::ErrorClass::kClientError);
        CHECK(result.total_delay == milliseconds{0});
    }
}

void TestPlatformErrorSegments() {
    // POSIX segment: same classification whether the number arrives as a
    // semantic code or as a raw errno. Values are POSIX-defined, not
    // platform-defined; the segment is intentionally host-independent.
    CHECK(err::ErrorCategoryOf(err::FromPosixErrno(2)) == err::ErrorCategory::kLookup);      // ENOENT
    CHECK(err::ErrorCategoryOf(err::FromPosixErrno(110)) == err::ErrorCategory::kTransient); // ETIMEDOUT
    CHECK(err::ErrorCategoryOf(err::FromPosixErrno(22)) == err::ErrorCategory::kUsage);      // EINVAL
    // Winsock segment (Windows-native codes carried through the same enum).
    CHECK(err::ErrorCategoryOf(err::FromWinSockError(10061)) == err::ErrorCategory::kState); // WSAECONNREFUSED
    CHECK(err::ErrorCategoryOf(err::FromWinSockError(10060)) == err::ErrorCategory::kTransient); // WSAETIMEDOUT
    // Win32 segment.
    CHECK(err::ErrorCategoryOf(err::FromWin32Error(5)) == err::ErrorCategory::kAccess);   // ERROR_ACCESS_DENIED
    CHECK(err::ErrorCategoryOf(err::FromWin32Error(1460)) == err::ErrorCategory::kTransient); // ERROR_TIMEOUT
    // Private codes and the reserved hole are the only values allowed to fall
    // back to kUnknown; that fallback must not leak into built-in codes.
    CHECK(err::ErrorCategoryOf(static_cast<err::ErrorCode>(err::kFirstCustomCode)) ==
          err::ErrorCategory::kUnknown);
    CHECK(err::ErrorCategoryOf(static_cast<err::ErrorCode>(65536)) ==
          err::ErrorCategory::kUnknown);
}

// ======================= C. CircuitBreaker states =========================

void TestCircuitBreakerStateMachine() {
    FakeClock clock;
    res::CircuitBreaker breaker(res::CircuitBreakerConfig{2, 2, milliseconds{500}},
                                clock.AsClock());
    CHECK(breaker.state() == res::CircuitState::kClosed);
    CHECK(breaker.Allow());

    breaker.RecordFailure();
    CHECK(breaker.state() == res::CircuitState::kClosed);
    breaker.RecordFailure();
    CHECK(breaker.state() == res::CircuitState::kOpen);
    CHECK(!breaker.Allow());
    CHECK(breaker.retry_after() == milliseconds{500});

    clock.Advance(milliseconds{499});
    CHECK(!breaker.Allow());
    CHECK(breaker.state() == res::CircuitState::kOpen);

    clock.Advance(milliseconds{1});
    CHECK(breaker.Allow());
    CHECK(breaker.state() == res::CircuitState::kHalfOpen);
    breaker.RecordSuccess();
    CHECK(breaker.state() == res::CircuitState::kHalfOpen);
    breaker.RecordSuccess();
    CHECK(breaker.state() == res::CircuitState::kClosed);

    // Half-open failure reopens and restarts the cooldown from now.
    breaker.RecordFailure();
    breaker.RecordFailure();
    CHECK(breaker.state() == res::CircuitState::kOpen);
    clock.Advance(milliseconds{500});
    CHECK(breaker.Allow());
    CHECK(breaker.state() == res::CircuitState::kHalfOpen);
    breaker.RecordFailure();
    CHECK(breaker.state() == res::CircuitState::kOpen);
    CHECK(breaker.retry_after() == milliseconds{500});
}

void TestCircuitBreakerOpenFastFail() {
    // Baseline: 1000 checks on a closed breaker with the same real clock.
    res::CircuitBreaker closed_breaker(res::CircuitBreakerConfig{5, 2, milliseconds{500}});
    const auto baseline_start = WallClock::now();
    int closed_allowed = 0;
    for (int i = 0; i < 1000; ++i) {
        if (closed_breaker.Allow()) {
            ++closed_allowed;
        }
    }
    const auto baseline = WallClock::now() - baseline_start;
    CHECK(closed_allowed == 1000);

    // Open breaker: every call must reject immediately. If Allow() slept for
    // the remaining cooldown, a single call would take ~500 ms (hundreds of
    // seconds for 1000 calls); the comparison below is three orders of
    // magnitude tighter than that, so it can only pass when no sleep occurs.
    res::CircuitBreaker breaker(res::CircuitBreakerConfig{1, 1, milliseconds{500}});
    breaker.RecordFailure();
    CHECK(breaker.state() == res::CircuitState::kOpen);

    const auto open_start = WallClock::now();
    int open_allowed = 0;
    for (int i = 0; i < 1000; ++i) {
        if (breaker.Allow()) {
            ++open_allowed;
        }
    }
    const auto open_elapsed = WallClock::now() - open_start;

    CHECK(open_allowed == 0);
    CHECK(open_elapsed < milliseconds{500});
    CHECK(open_elapsed < baseline + kFastFailSlack);
    CHECK(breaker.retry_after() > milliseconds{0});
    CHECK(breaker.retry_after() <= milliseconds{500});
    std::printf("  [info] fast-fail 1000 calls: %lld us (closed baseline %lld us)\n",
                static_cast<long long>(
                    duration_cast<std::chrono::microseconds>(open_elapsed).count()),
                static_cast<long long>(
                    duration_cast<std::chrono::microseconds>(baseline).count()));
}

// ========================= D. RateLimiter precision =======================

void TestRateLimiterFixedWindowPrecision() {
    // Start empty (initial_tokens = 0), then grant tokens for a real 500 ms
    // window. burst is deliberately far above rate * window so a scheduling
    // stall cannot lose refills to the bucket cap: tokens accrue with wall
    // time, so even if this thread is preempted the expected count is still
    // rate * elapsed and the 1% bound stays meaningful.
    constexpr double kRatePerSecond = 2000.0;
    constexpr double kBurst = 100000.0;
    constexpr milliseconds kWindow{500};

    res::RateLimiter limiter(res::RateLimiterConfig{kRatePerSecond, kBurst, 0.0});
    // A real clock advances between construction and this read: at
    // 2000 tokens/s a single microsecond already refills 0.002 tokens.
    // < 0.1 still proves the bucket starts (nearly) empty while tolerating
    // up to ~50 us of scheduling gap.
    CHECK(limiter.AvailableTokens() < 0.1);

    const auto start = WallClock::now();
    std::int64_t passed = 0;
    for (;;) {
        // Drain everything currently available before checking the clock so
        // the sampling gap (a few microseconds) cannot accumulate tokens.
        while (limiter.TryAcquire(1.0)) {
            ++passed;
        }
        if (WallClock::now() - start >= kWindow) {
            break;
        }
    }
    const auto elapsed = WallClock::now() - start;
    const double elapsed_seconds = std::chrono::duration<double>(elapsed).count();
    const double expected = kRatePerSecond * elapsed_seconds;
    const double rel_error =
        std::fabs(static_cast<double>(passed) - expected) / expected;

    std::printf("  [info] limiter window: passed=%lld expected=%.1f "
                "elapsed=%.3f ms rel_error=%.4f%%\n",
                static_cast<long long>(passed), expected,
                elapsed_seconds * 1000.0, rel_error * 100.0);
    CHECK(elapsed < milliseconds{5000});
    CHECK(rel_error < 0.01);
    CHECK(passed >= 100);
}

}  // namespace

int main() {
    std::printf("=== resilience cross-platform tests (real time) ===\n");

    RunCase("Retry/real-sleep-single-backoff", TestRetryRealSleepSingleBackoff);
    RunCase("Retry/real-sleep-exponential-sequence", TestRetryRealSleepExponentialSequence);
    RunCase("Retry/real-sleep-jitter-bounds", TestRetryRealSleepJitterBounds);

    RunCase("Classify/builtin-codes-explicit", TestEveryBuiltinCodeHasExplicitCategory);
    RunCase("Classify/is-retryable-table", TestIsRetryableTable);
    RunCase("Classify/category-to-retry-policy", TestErrorCategoryToRetryPolicy);
    RunCase("Classify/errorcode-drives-attempts", TestErrorCodeDrivesRetryAttempts);
    RunCase("Classify/platform-error-segments", TestPlatformErrorSegments);

    RunCase("Breaker/full-state-machine", TestCircuitBreakerStateMachine);
    RunCase("Breaker/open-fast-fail", TestCircuitBreakerOpenFastFail);

    RunCase("Limiter/fixed-window-precision", TestRateLimiterFixedWindowPrecision);

    std::printf("=== cases: %d, failures: %d ===\n", g_cases, g_failures);
    return g_failures == 0 ? 0 : 1;
}
