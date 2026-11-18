// API surface coverage supplement for the concurrency module (task 4).
// Covers public entry points that no existing tests/concurrency file calls
// directly. Pure ASCII; builds standalone, no CMake registration.
#include "go2cpp/channel.hpp"
#include "go2cpp/concurrency/context.hpp"
#include "go2cpp/concurrency/core/timer.hpp"
#include "go2cpp/concurrency/fiber_local.hpp"
#include "go2cpp/concurrency/future.hpp"
#include "go2cpp/concurrency/singleflight.hpp"

#include <cstdio>
#include <string>
#include <tuple>
#include <utility>

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "[api] FAILED: %s\n", what);
    ++g_failures;
  }
}

void SelectValueSurface() {
  go2cpp::SelectValue empty;
  Check(!empty.HasValue(), "SelectValue default empty");
  Check(empty.Type() == typeid(void), "SelectValue empty Type");
  Check(empty.Get<int>() == nullptr, "SelectValue empty Get");
  Check(empty.GetMutable<int>() == nullptr, "SelectValue empty GetMutable");
  Check(!empty.As<int>().has_value(), "SelectValue empty As");
  Check(!empty.Take<int>().has_value(), "SelectValue empty Take");

  go2cpp::SelectValue from = go2cpp::SelectValue::From(42);
  Check(from.HasValue(), "SelectValue::From HasValue");
  Check(from.Type() == typeid(int), "SelectValue::From Type");
  Check(from.Get<int>() != nullptr && *from.Get<int>() == 42,
        "SelectValue::From Get");
  int* mutable_value = from.GetMutable<int>();
  Check(mutable_value != nullptr, "SelectValue::From GetMutable");
  if (mutable_value != nullptr) {
    *mutable_value = 43;
  }
  Check(from.As<int>().value_or(0) == 43, "SelectValue::From As");
  Check(from.Take<int>().value_or(0) == 43, "SelectValue::From Take");

  go2cpp::SelectValue from_any =
      go2cpp::SelectValue::FromAny(std::any(std::string("abc")));
  Check(from_any.HasValue(), "SelectValue::FromAny HasValue");
  Check(from_any.Type() == typeid(std::string), "SelectValue::FromAny Type");
  Check(from_any.Get<std::string>() != nullptr &&
            *from_any.Get<std::string>() == "abc",
        "SelectValue::FromAny Get");
  Check(from_any.ToAny().has_value(), "SelectValue::ToAny");
  Check(!go2cpp::SelectValue::FromAny(std::any()).HasValue(),
        "SelectValue::FromAny empty");

  auto caster = go2cpp::MakeCaster<int, long>([](int value) {
    return static_cast<long>(value) * 2;
  });
  Check(caster != nullptr, "MakeCaster non-null");
  const go2cpp::SelectValue casted =
      caster->Cast(go2cpp::SelectValue::From(21));
  Check(casted.Get<long>() != nullptr && *casted.Get<long>() == 42,
        "SelectCaster::Cast");
  auto named = go2cpp::MakeSelectCaster<int, long>([](int value) {
    return static_cast<long>(value);
  });
  Check(named != nullptr, "MakeSelectCaster non-null");
}

void ContextKeySurface() {
  go2cpp::ContextKey<int> first("api-surface");
  go2cpp::ContextKey<int> second("api-surface");
  Check(first.Identity() != nullptr, "ContextKey::Identity non-null");
  Check(first.Identity() == first.Identity(), "ContextKey::Identity stable");
  Check(first.Identity() != second.Identity(),
        "ContextKey::Identity distinct");
  Check(first.Anchor() != nullptr, "ContextKey::Anchor non-null");
  Check(first.Anchor() == first.Anchor(), "ContextKey::Anchor stable");
}

void TimerNameSurface() {
  using go2cpp::core::TimerSource;
  using go2cpp::core::TimerThreadState;
  Check(std::string(go2cpp::core::TimerSourceName(TimerSource::kChannel)) ==
            "kChannel",
        "TimerSourceName kChannel");
  Check(std::string(go2cpp::core::TimerSourceName(
            static_cast<TimerSource>(200))) == "kUnknown",
        "TimerSourceName unknown");
  Check(std::string(go2cpp::core::TimerThreadStateName(
            TimerThreadState::kWaiting)) == "kWaiting",
        "TimerThreadStateName kWaiting");
  Check(std::string(go2cpp::core::TimerThreadStateName(
            static_cast<TimerThreadState>(200))) == "kUnknown",
        "TimerThreadStateName unknown");
}

void TimerDecisionSurface() {
  using go2cpp::core::TimerDecision;
  const TimerDecision stop = TimerDecision::Stop();
  Check(stop.kind() == TimerDecision::Kind::kStop, "TimerDecision Stop");
  const TimerDecision cont = TimerDecision::Continue();
  Check(cont.kind() == TimerDecision::Kind::kContinue,
        "TimerDecision Continue");
  Check(cont.delay() == std::chrono::steady_clock::duration::zero(),
        "TimerDecision Continue delay");
  const TimerDecision after =
      TimerDecision::ContinueAfter(std::chrono::milliseconds(5));
  Check(after.kind() == TimerDecision::Kind::kAfter,
        "TimerDecision ContinueAfter");
  Check(after.delay() == std::chrono::milliseconds(5),
        "TimerDecision ContinueAfter delay");
  const auto deadline = std::chrono::steady_clock::now();
  const TimerDecision at = TimerDecision::ContinueAt(deadline);
  Check(at.kind() == TimerDecision::Kind::kAt, "TimerDecision ContinueAt");
  Check(at.deadline() == deadline, "TimerDecision ContinueAt deadline");
}

void FiberContextSurface() {
  const go2cpp::FiberContextFrame frame = go2cpp::Fiber::CurrentContext();
  (void)frame;
  const go2cpp::FiberContextSnapshot snapshot =
      go2cpp::Fiber::CurrentContextSnapshot();
  Check(snapshot.size() >= 1, "CurrentContextSnapshot root frame");
}

void FiberLocalSurface() {
  go2cpp::FiberLocal<int> local;
  int& created = local.get_or_create(7);
  Check(created == 7, "FiberLocal get_or_create value");
  Check(local.TryGet() == &created, "FiberLocal TryGet same object");
  Check(local.try_get() == &created, "FiberLocal try_get same object");
  local.Reset();
  Check(local.try_get() == nullptr, "FiberLocal Reset clears");
}

void SingleFlightSurface() {
  go2cpp::concurrency::Group group;
  Check(group.Size() == 0, "singleflight Group initial size");
  int calls = 0;
  auto result = group.Do("api-key", [&calls]() {
    ++calls;
    return 9;
  });
  Check(calls == 1, "singleflight Do ran once");
  Check(std::get<0>(result).Get<int>() == 9,
        "singleflight result value");
  Check(!std::get<1>(result), "singleflight executor flag");
  group.Forget("api-key");
  Check(group.Size() == 0, "singleflight Forget");
}

void FutureUntilSurface() {
  go2cpp::Promise<int> promise;
  go2cpp::Future<int> future = promise.GetFuture();
  promise.SetValue(11);
  const go2cpp::FutureResult<int> result =
      future.GetResultUntil({}, std::nullopt);
  Check(result.status == go2cpp::FutureStatus::kReady,
        "Future GetResultUntil ready");
  Check(result.value != nullptr && *result.value == 11,
        "Future GetResultUntil value");
}

}  // namespace

int main() {
  SelectValueSurface();
  ContextKeySurface();
  TimerNameSurface();
  TimerDecisionSurface();
  FiberContextSurface();
  FiberLocalSurface();
  SingleFlightSurface();
  FutureUntilSurface();
  if (g_failures == 0) {
    std::printf("api surface: ALL PASS\n");
    return 0;
  }
  std::printf("api surface: %d FAILED\n", g_failures);
  return 1;
}
