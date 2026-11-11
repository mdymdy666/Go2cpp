/**
 * @file test_debug_platform.cpp
 * @brief Cross-platform contract tests for the debug module.
 *
 * Windows:
 * - DebugServer (Unix domain socket + /proc) has no usable implementation, but
 *   src/debug/debug_server.cpp IS part of the Windows build (2026-11-11
 *   de-gated): every public symbol exists and fails explicitly with
 *   "platform-unsupported".  The old failure mode was LNK2019 at link time;
 *   it is now a run-time contract asserted by
 *   TestDebugServerWindowsContract().
 * - /proc-dependent APIs are POSIX-only.  The Windows failure mode is a
 *   missing symbol, not a runtime error code; no `kPlatformUnsupported`
 *   value is fabricated here.
 *
 * POSIX:
 * - DebugServer::Instance() is callable; in a GO2CPP_DEBUG_DUMP=OFF build
 *   Start() must fail loudly with "debug-dump-disabled".
 *
 * Both platforms:
 * - Debug event codes are labels, not error codes (compile-time guard).
 * - WriteDumpFile overwrites an existing file, exercising the std::rename
 *   fallback used on Windows where rename() does not replace a target.
 * - EventRing: disabled contract when OFF; 256/64 ring overwrite and
 *   ReadSince cursor semantics when ON.
 */

#include "go2cpp/concurrency/core/timer.hpp"
#include "go2cpp/debug/debug_dump.hpp"
#include "go2cpp/debug/debug_event_ring.hpp"
#include "go2cpp/debug/debug_server.hpp"
#include "go2cpp/error/code.hpp"

#include "test_support.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using go2cpp::debug::DumpPayload;
using go2cpp::debug::EventCursor;
using go2cpp::debug::EventRecord;
using go2cpp::debug::EventRing;
using go2cpp::debug::PrimitiveReasonCode;
using go2cpp::debug::SchedEventCode;
using go2cpp::debug::WriteDumpFile;
using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorCodeName;

// ---------------------------------------------------------------------------
// Compile-time guard 1: event codes are not error codes.
//
// PrimitiveReasonCode / SchedEventCode are diagnostic labels carried in event
// records; ErrorCode is the public error vocabulary.  Their numeric ranges
// overlap on purpose (3 is both kChannelRecv and kInvalidArgument), so an
// implicit conversion would silently turn a diagnostic label into an error.
// If someone adds an ErrorCode bridge, these static_asserts go red.
// ---------------------------------------------------------------------------
static_assert(!std::is_convertible_v<PrimitiveReasonCode, ErrorCode>,
              "PrimitiveReasonCode is an event label, not an ErrorCode");
static_assert(!std::is_convertible_v<SchedEventCode, ErrorCode>,
              "SchedEventCode is an event label, not an ErrorCode");
static_assert(
    std::is_same_v<std::underlying_type_t<PrimitiveReasonCode>, std::uint16_t>,
    "PrimitiveReasonCode must stay a 16-bit event label");
static_assert(
    std::is_same_v<std::underlying_type_t<SchedEventCode>, std::uint16_t>,
    "SchedEventCode must stay a 16-bit event label");
static_assert(std::is_same_v<std::underlying_type_t<ErrorCode>, std::int32_t>,
              "ErrorCode must stay the 32-bit public error vocabulary");

#if defined(_WIN32)
// Compile-time guard 2: DebugServer stays declared AND implemented on Windows
// (explicit-failure stub).  decltype() is an unevaluated context here; the
// run-time contract is covered by TestDebugServerWindowsContract().
static_assert(
    std::is_same_v<decltype(go2cpp::debug::DebugServer::Instance()),
                   go2cpp::debug::DebugServer&>,
    "DebugServer::Instance() must stay declared on Windows");
#endif

/// Collect arg2 markers of one event code from the current snapshot, in
/// publish order.  Used to prove which end of a full ring survived.
std::vector<std::uint64_t> CollectArg2(SchedEventCode code) {
    std::vector<std::uint64_t> values;
    for (const EventRecord& record : EventRing::Snapshot()) {
        if (record.code == static_cast<std::uint32_t>(code)) {
            values.push_back(record.arg2);
        }
    }
    return values;
}

// ---------------------------------------------------------------------------
// 1. Event codes do not participate in the ErrorCode vocabulary.
// ---------------------------------------------------------------------------
void TestEventCodesNotErrorCodes() {
    go2cpp_tests::announce(
        "debug-platform: event codes are not ErrorCode values");

    // Same numeric value, different vocabulary: 3 is PrimitiveReasonCode
    // kChannelRecv and ErrorCode kInvalidArgument.
    const auto primitive_value =
        static_cast<std::uint16_t>(PrimitiveReasonCode::kChannelRecv);
    const auto error_value = static_cast<std::int32_t>(ErrorCode::kInvalidArgument);
    GO2CPP_CHECK(primitive_value == 3);
    GO2CPP_CHECK(error_value == 3);
    const char* primitive_name =
        go2cpp::debug::PrimitiveReasonName(PrimitiveReasonCode::kChannelRecv);
    GO2CPP_CHECK(primitive_name != nullptr);
    GO2CPP_CHECK(std::string_view(primitive_name) !=
                 ErrorCodeName(ErrorCode::kInvalidArgument));

    // 0 is SchedEventCode kUnknown and ErrorCode kWrappedError.
    GO2CPP_CHECK(std::string_view(go2cpp::debug::SchedEventCodeName(
                     SchedEventCode::kUnknown)) !=
                 ErrorCodeName(ErrorCode::kWrappedError));

    // Unknown labels fall back to kUnknown, never to an ErrorCode name.
    GO2CPP_CHECK(std::string_view(go2cpp::debug::PrimitiveReasonName(
                     static_cast<PrimitiveReasonCode>(999))) !=
                 ErrorCodeName(ErrorCode::kUnknown));
}

// ---------------------------------------------------------------------------
// 2. RegisterTimer / DebugServer platform contract.
// ---------------------------------------------------------------------------
void TestRegisterTimerContract() {
    go2cpp_tests::announce("debug-platform: RegisterTimer platform contract");
    go2cpp::core::TimerService service;

#if defined(_WIN32)
    // Windows: no DebugServer implementation exists, so RegisterTimer has
    // nowhere to mount.  It must report "not registered" instead of silently
    // pretending success (and must not crash or touch the service).
    GO2CPP_CHECK(!go2cpp::debug::RegisterTimer("", service));
    GO2CPP_CHECK(!go2cpp::debug::RegisterTimer("timer", service));
    // Repeated calls stay false (no cached success).
    GO2CPP_CHECK(!go2cpp::debug::RegisterTimer("timer", service));
#else
    GO2CPP_CHECK(!go2cpp::debug::RegisterTimer("", service));
    GO2CPP_CHECK(go2cpp::debug::RegisterTimer("timer", service));

    auto& server = go2cpp::debug::DebugServer::Instance();
    GO2CPP_CHECK(!server.running());
    GO2CPP_CHECK(server.Unregister("timer"));

    if (!EventRing::Enabled()) {
        // OFF build: Start() must fail loudly, not return true silently.
        GO2CPP_CHECK(!server.Start());
        GO2CPP_CHECK(server.last_error() == "debug-dump-disabled");
        // Repeated Start() keeps the same explicit error.
        GO2CPP_CHECK(!server.Start());
        GO2CPP_CHECK(server.last_error() == "debug-dump-disabled");
    }
#endif
}

// ---------------------------------------------------------------------------
// 3. WriteDumpFile: overwrite an existing file (std::rename fallback).
// ---------------------------------------------------------------------------
void TestWriteDumpFileOverwrite() {
    go2cpp_tests::announce("debug-platform: WriteDumpFile overwrite/fallback");
    const std::string path = "go2cpp_debug_platform_dump_test.txt";
    const std::string temporary = path + ".tmp";
    std::remove(path.c_str());
    std::remove(temporary.c_str());

    DumpPayload first;
    first.text = "first-text\n";
    first.json = "{\"round\":1}\n";
    DumpPayload second;
    second.text = "second-text-longer\n";
    second.json = "{\"round\":2,\"longer\":true}\n";

    std::string error;
    GO2CPP_CHECK(WriteDumpFile(path, first, false, &error));
    GO2CPP_CHECK(error.empty());
    // Second write to the same path: POSIX rename() replaces the target; on
    // Windows rename() fails with EEXIST and the fopen("wb") fallback must
    // take over.  Either way the final content is the second payload.
    GO2CPP_CHECK(WriteDumpFile(path, second, true, &error));
    GO2CPP_CHECK(error.empty());

    std::ifstream input(path, std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    GO2CPP_CHECK(content == second.json);
    // No temporary file is left behind on either path.
    GO2CPP_CHECK(std::remove(temporary.c_str()) != 0);

    // Failure path: the parent directory does not exist.
    std::string failure;
    const std::string missing = "go2cpp_debug_platform_missing_dir/x.txt";
    GO2CPP_CHECK(!WriteDumpFile(missing, first, false, &failure));
    GO2CPP_CHECK(!failure.empty());
    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 4. EventRing: disabled contract (GO2CPP_DEBUG_DUMP=OFF build).
// ---------------------------------------------------------------------------
void TestRingDisabledContract() {
    go2cpp_tests::announce("debug-platform: EventRing disabled contract");
    GO2CPP_CHECK(!EventRing::Enabled());
    EventRing::Reset();
    EventRing::ResetTotals();
    EventRing::Record(SchedEventCode::kMutexLock, 1, 1);
    EventRing::RecordSampled(SchedEventCode::kMutexFastLock, 1, 1, 1);
    EventRing::RecordTimer(SchedEventCode::kTimerArm, 7, 9, 0, 0);
    GO2CPP_CHECK(EventRing::TotalCountAll() == 0);
    GO2CPP_CHECK(EventRing::PublishedEvents() == 0);
    GO2CPP_CHECK(EventRing::Snapshot().empty());
    GO2CPP_CHECK(EventRing::CurrentCursor().ts_ns == 0);
    GO2CPP_CHECK(EventRing::ReadSince(EventCursor{}).empty());
    // The text dump still advertises the disabled state instead of pretending
    // to contain events.
    GO2CPP_CHECK(EventRing::DumpText().find("enabled=false") !=
                 std::string::npos);
}

// ---------------------------------------------------------------------------
// 5. EventRing: a full ring overwrites the oldest and keeps the newest
//    (GO2CPP_DEBUG_DUMP=ON build).
// ---------------------------------------------------------------------------
void TestRingOverwriteNewest() {
    go2cpp_tests::announce("debug-platform: EventRing overwrite keeps newest");
    GO2CPP_CHECK(EventRing::Enabled());
    go2cpp::debug::SetDebugEventSampleEvery(1, 1);
    EventRing::Reset();
    EventRing::ResetTotals();

    // Normal segment: 1000 > kCapacity(256).  The newest 256 must survive,
    // the oldest 744 must be overwritten (not the other way round).
    constexpr std::uint64_t kNormal = 1000;
    for (std::uint64_t index = 0; index < kNormal; ++index) {
        EventRing::Record(SchedEventCode::kStealFail, 0, index);
    }
    const std::vector<std::uint64_t> normal_kept =
        CollectArg2(SchedEventCode::kStealFail);
    GO2CPP_CHECK(normal_kept.size() == EventRing::kCapacity);
    GO2CPP_CHECK(normal_kept.front() == kNormal - EventRing::kCapacity);
    GO2CPP_CHECK(normal_kept.back() == kNormal - 1);
    bool contiguous = true;
    for (std::size_t index = 0; index < normal_kept.size(); ++index) {
        if (normal_kept[index] != kNormal - EventRing::kCapacity + index) {
            contiguous = false;
        }
    }
    GO2CPP_CHECK(contiguous);
    // Cumulative counters are independent of ring overwrite.
    GO2CPP_CHECK(EventRing::TotalCount(SchedEventCode::kStealFail) == kNormal);

    // Critical segment: 100 > kCriticalCapacity(64); the newest 64 survive.
    EventRing::Reset();
    EventRing::ResetTotals();
    constexpr std::uint64_t kCritical = 100;
    for (std::uint64_t index = 0; index < kCritical; ++index) {
        EventRing::Record(SchedEventCode::kWakeRequest, 9, index);
    }
    const std::vector<std::uint64_t> critical_kept =
        CollectArg2(SchedEventCode::kWakeRequest);
    GO2CPP_CHECK(critical_kept.size() == EventRing::kCriticalCapacity);
    GO2CPP_CHECK(critical_kept.front() ==
                 kCritical - EventRing::kCriticalCapacity);
    GO2CPP_CHECK(critical_kept.back() == kCritical - 1);
    // Critical overflow does not consume normal-segment slots.
    GO2CPP_CHECK(CollectArg2(SchedEventCode::kStealFail).empty());

    // ReadSince: strictly-after cursor, no duplicates and no gaps.
    EventRing::Reset();
    EventRing::ResetTotals();
    constexpr std::uint64_t kSmall = 10;
    for (std::uint64_t index = 0; index < kSmall; ++index) {
        EventRing::Record(SchedEventCode::kStealFail, 0, index);
    }
    const std::vector<EventRecord> all = EventRing::ReadSince(EventCursor{});
    GO2CPP_CHECK(all.size() == kSmall);
    const std::vector<EventRecord> after_five =
        EventRing::ReadSince(go2cpp::debug::CursorOf(all[4]));
    GO2CPP_CHECK(after_five.size() == kSmall - 5);
    GO2CPP_CHECK(after_five.front().arg2 == 5);
    GO2CPP_CHECK(after_five.back().arg2 == kSmall - 1);
    // A cursor at the newest event yields nothing (no duplicates).
    GO2CPP_CHECK(
        EventRing::ReadSince(go2cpp::debug::CursorOf(all.back())).empty());

    go2cpp::debug::SetDebugEventSampleEvery(0, 0);
}

#if defined(_WIN32)
// ---------------------------------------------------------------------------
// DebugServer on Windows: 全部公开符号存在，且每个入口都是**显式失败**。
//
// 这正是 2026-11-11 拆门的目的：拆之前 Windows 上调用 Instance() 直接
// LNK2019（连测都写不出来）；拆之后必须能在运行期断言「失败且说清原因」。
// 若有人把某个桩改成返回成功，下面的断言会立刻变红。
// ---------------------------------------------------------------------------
void TestDebugServerWindowsContract() {
    go2cpp_tests::announce(
        "debug-platform: DebugServer Windows explicit failure");
    using go2cpp::debug::DebugServer;

    DebugServer& server = DebugServer::Instance();
    GO2CPP_CHECK(!server.running());
    GO2CPP_CHECK(server.path().empty());
    GO2CPP_CHECK(DebugServer::DefaultPath().empty());

    GO2CPP_CHECK(!server.Start());
    GO2CPP_CHECK(!server.running());
    const std::string error = server.last_error();
    GO2CPP_CHECK(!error.empty());
    GO2CPP_CHECK(error.find("platform-unsupported") != std::string::npos);

    // 注册/卸载/组件列表：全部显式失败，且 provider 一次都不被调用。
    int provider_calls = 0;
    GO2CPP_CHECK(!server.Register("probe", "never registered", [&]() {
        ++provider_calls;
        return DumpPayload{};
    }));
    GO2CPP_CHECK(!server.Unregister("probe"));
    GO2CPP_CHECK(server.Components().empty());
    GO2CPP_CHECK(provider_calls == 0);

    // Dump：返回 Unavailable，而不是「空但成功」。
    const DumpPayload payload = server.Dump("probe");
    GO2CPP_CHECK(!payload.available);
    GO2CPP_CHECK(payload.reason == "platform-unsupported");

    // 两个命令入口：返回结构化错误串，不是成功响应。
    GO2CPP_CHECK(server.HandleCommand("STATUS").find("platform-unsupported") !=
                 std::string::npos);
    GO2CPP_CHECK(server.HandleJsonCommand("{\"cmd\":\"status\"}").find(
                     "platform-unsupported") != std::string::npos);

    // HTTP 探针同样不可用：端口 0、请求返回错误对象。
    GO2CPP_CHECK(DebugServer::DefaultHttpPort() == 0);
    GO2CPP_CHECK(server.http_last_error().empty());
    GO2CPP_CHECK(server.HandleHttpRequest("/debug/status").find(
                     "platform-unsupported") != std::string::npos);

    server.Stop();  // 幂等：没运行过也不崩
    GO2CPP_CHECK(!server.running());
}
#endif

}  // namespace

int main() {
    std::printf(
        "=== debug-platform contract tests (GO2CPP_DEBUG_DUMP=%d, "
        "WIN32=%d) ===\n",
        EventRing::Enabled() ? 1 : 0,
#if defined(_WIN32)
        1
#else
        0
#endif
    );
    TestEventCodesNotErrorCodes();
    TestRegisterTimerContract();
#if defined(_WIN32)
    TestDebugServerWindowsContract();
#endif
    TestWriteDumpFileOverwrite();
    if (EventRing::Enabled()) {
        TestRingOverwriteNewest();
    } else {
        TestRingDisabledContract();
    }
    const int failures = go2cpp_tests::g_failures.load();
    std::printf("[debug-platform] failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
