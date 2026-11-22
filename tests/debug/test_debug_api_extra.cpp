/**
 * @file test_debug_api_extra.cpp
 * @brief Direct-call coverage for debug public APIs that the existing
 *        tests/debug sources do not call directly.
 *
 * Scope (see docs/reports/t3/module/debug.md section 9):
 *   - EventBuffer: PushBatch / PeekAt / Capacity / Size / Pushed / Dropped / Clear
 *   - DebugEventCollector: SetFlushBatch / FlushBatch / StagedOnThisThread /
 *     Flush / FlushStaging / OnEvent / Peek / Drain / Clear
 *   - TextDump: Head / Key / KeyHex / str / Take
 *   - DebugBreakpoints: Add / ShouldStop / Hits / TotalHits / Waiting / Resume /
 *     ResumeAll / SetEnabled / Size / Snapshot / DumpText / ResetStats / Clear /
 *     Remove / Checkpoint / ScopedCheckpoint
 *   - DebugMutex / DebugConditionVariable / DebugWaitGroup: null-proxy snapshots
 *   - DebugServer: running / http_running / http_port / DefaultPath / DefaultHttpPort
 *   - EventRing: BindProcessor / UnbindProcessor / BoundProcessor /
 *     BindTask / UnbindTask / BoundTask / ThreadCount / DroppedThreads
 *   - debug_resources helpers: ResourceKindName / ParseResourceKind /
 *     ResourceResultName / ResourceValueDigest / *SampleEvery /
 *     FiberStateNameForDebug / GetResourceReplaySink / Reset* / *Count / *Dropped
 *
 * ASCII only. Standalone main so it can be registered as its own ctest target
 * without touching the go2cpp_tests suite.
 */

#include "go2cpp/debug.hpp"
#include "go2cpp/scheduler.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

go2cpp::SchedulerEvent MakeEvent(go2cpp::GId task_id, int type_index) {
    go2cpp::SchedulerEvent event;
    event.type = static_cast<go2cpp::SchedulerEventType>(type_index);
    event.task_id = task_id;
    event.machine_id = 1;
    event.processor_id = 0;
    event.timestamp = std::chrono::steady_clock::now();
    return event;
}

void TestEventBuffer() {
    using go2cpp::debug::EventBuffer;
    EventBuffer buffer(4);
    CHECK(buffer.Capacity() == 4);
    CHECK(buffer.Size() == 0);
    CHECK(buffer.Push(MakeEvent(100, 2)));
    CHECK(buffer.Push(MakeEvent(101, 3)));
    CHECK(buffer.Pushed() == 2);
    CHECK(buffer.Dropped() == 0);

    const go2cpp::SchedulerEvent batch[3] = {
        MakeEvent(102, 4), MakeEvent(103, 5), MakeEvent(104, 6)};
    // Two free slots: the batch is truncated and the rest counted as dropped.
    CHECK(buffer.PushBatch(batch, 3) == 2);
    CHECK(buffer.PushBatch(nullptr, 3) == 0);
    CHECK(buffer.PushBatch(batch, 0) == 0);
    CHECK(buffer.Size() == 4);
    CHECK(buffer.Dropped() == 1);
    CHECK(!buffer.Push(MakeEvent(105, 7)));
    CHECK(buffer.Dropped() == 2);

    go2cpp::SchedulerEvent out;
    CHECK(buffer.PeekAt(0, &out));
    CHECK(out.task_id == 100);
    CHECK(!buffer.PeekAt(4, &out));
    CHECK(!buffer.PeekAt(0, nullptr));

    CHECK(buffer.Pop(&out));
    CHECK(out.task_id == 100);
    CHECK(!buffer.Pop(nullptr));
    CHECK(buffer.Size() == 3);

    while (buffer.Pop(&out)) {
    }
    CHECK(buffer.Size() == 0);
    CHECK(!buffer.Pop(&out));
    buffer.Clear();
    CHECK(buffer.Size() == 0);
}

void TestEventCollector() {
    using go2cpp::debug::DebugEventCollector;
    DebugEventCollector collector(64);
    CHECK(collector.Capacity() == 64);
    collector.SetFlushBatch(3);
    CHECK(collector.FlushBatch() == 3);

    collector.OnEvent(MakeEvent(1, 0));
    CHECK(collector.StagedOnThisThread() == 1);
    collector.OnEvent(MakeEvent(2, 1));
    collector.OnEvent(MakeEvent(3, 2));  // reaches the batch threshold
    CHECK(collector.StagedOnThisThread() == 0);
    CHECK(collector.Captured() == 3);
    CHECK(collector.Pending() == 3);

    const std::vector<go2cpp::SchedulerEvent> peeked = collector.Peek();
    CHECK(peeked.size() == 3);
    CHECK(collector.Pending() == 3);

    const std::vector<go2cpp::SchedulerEvent> drained = collector.Drain();
    CHECK(drained.size() == 3);
    CHECK(collector.Pending() == 0);

    collector.OnEvent(MakeEvent(4, 0));
    CHECK(collector.StagedOnThisThread() == 1);
    collector.OnEvent(MakeEvent(5, 0));
    CHECK(collector.Flush() == 2);
    CHECK(collector.Captured() == 5);
    CHECK(collector.Dropped() == 0);

    collector.Clear();
    CHECK(collector.Pending() == 0);
    CHECK(!collector.DumpText().empty());
}

void TestTextDump() {
    go2cpp::debug::TextDump dump;
    dump.Head("api_extra", 2);
    dump.Key("name", "value");
    dump.KeyHex("mask", 0x1fU);
    dump.Raw("tail=1\n");
    const std::string text = dump.str();
    CHECK(text.find("schema=api_extra") != std::string::npos);
    CHECK(text.find("version=2") != std::string::npos);
    CHECK(text.find("name=value") != std::string::npos);
    CHECK(text.find("mask=0x1f") != std::string::npos);
    CHECK(text.find("tail=1") != std::string::npos);
    CHECK(dump.Take() == text);
    CHECK(dump.str().empty());
}

void TestBreakpoints() {
    using namespace go2cpp::debug;
    DebugBreakpoints& registry = DebugBreakpoints::Instance();
    registry.Clear();
    registry.ResetStats();

    BreakpointSpec spec;
    spec.name = "api_extra_cp";
    spec.skip = 1;
    spec.once = true;
    const std::uint64_t id = registry.Add(spec);
    CHECK(id > 0);
    CHECK(registry.Size() == 1);
    CHECK(registry.ShouldStop("api_extra_cp", 0) == 0);  // skip 1
    CHECK(registry.ShouldStop("api_extra_cp", 0) == id); // hit
    CHECK(registry.ShouldStop("api_extra_cp", 0) == 0);  // once disabled
    CHECK(registry.Hits(id) == 1);
    CHECK(registry.TotalHits() >= 1);
    CHECK(registry.Waiting().size() == 1);
    CHECK(!registry.Snapshot().empty());
    CHECK(!registry.DumpText().empty());
    CHECK(registry.Resume(id));
    CHECK(registry.Waiting().empty());
    CHECK(registry.SetEnabled(id, true));
    CHECK(!registry.SetEnabled(9999999, false));

    BreakpointSpec scoped_spec;
    scoped_spec.name = "api_extra_scoped";
    scoped_spec.once = true;
    const std::uint64_t scoped_id = registry.Add(scoped_spec);
    {
        ScopedCheckpoint scoped("api_extra_scoped");
        CHECK(scoped.hit());
        CHECK(scoped.id() == scoped_id);
    }
    CHECK(registry.Waiting().empty());
    CHECK(registry.Hits(scoped_id) == 1);
    CHECK(Checkpoint("api_extra_absent") == 0);

    registry.ResetStats();
    CHECK(registry.TotalHits() == 0);
    CHECK(registry.Remove(id));
    CHECK(registry.Remove(scoped_id));
    CHECK(registry.Size() == 0);
    registry.ResumeAll();
}

void TestSyncProxies() {
    go2cpp::debug::DebugMutex mutex_proxy(nullptr);
    CHECK(!mutex_proxy.Held());
    CHECK(mutex_proxy.Waiters() == 0);
    CHECK(!mutex_proxy.Snapshot().held);
    CHECK(!mutex_proxy.Dump().held);

    go2cpp::debug::DebugConditionVariable cond_proxy(nullptr);
    CHECK(cond_proxy.Waiters() == 0);
    CHECK(cond_proxy.Dump().waiters == 0);

    go2cpp::debug::DebugWaitGroup group_proxy(nullptr);
    CHECK(group_proxy.Count() == 0);
    CHECK(group_proxy.Waiters() == 0);
    CHECK(group_proxy.Dump().waiters == 0);
}

void TestServerQueries() {
    go2cpp::debug::DebugServer& server = go2cpp::debug::DebugServer::Instance();
    CHECK(!server.running());
    CHECK(!server.http_running());
    CHECK(server.http_port() == 0);
#if defined(_WIN32)
    // Windows 契约：没有 Unix socket，DebugServer::DefaultPath() 返回空串
    // （src/debug/debug_server.cpp）；tests/debug/test_debug_platform.cpp
    // 的 Windows 契约测试同样断言为空。Linux 返回真实 socket 路径。
    CHECK(server.DefaultPath().empty());
#else
    CHECK(!server.DefaultPath().empty());
#endif
    CHECK(server.DefaultHttpPort() <= 65535U);
}

void TestEventRingBindings() {
    using go2cpp::debug::EventRing;
    EventRing::BindProcessor(7);
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    CHECK(EventRing::BoundProcessor() == 7);
#else
    CHECK(EventRing::BoundProcessor() == go2cpp::debug::kInvalidProcessorId);
#endif
    EventRing::UnbindProcessor();
    CHECK(EventRing::BoundProcessor() == go2cpp::debug::kInvalidProcessorId);

    EventRing::BindTask(1234);
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    CHECK(EventRing::BoundTask() == 1234);
#else
    CHECK(EventRing::BoundTask() == 0);
#endif
    EventRing::UnbindTask();
    CHECK(EventRing::BoundTask() == 0);

    CHECK(EventRing::ThreadCount() <= 128);
    CHECK(EventRing::DroppedThreads() == 0);
    // PublishedEvents() 返回无符号量，`>= 0` 恒真（MinGW -Wtype-limits）；改为有界断言：
    // 本用例发布的事件数不应超过线程数上限 × 每线程上限。
    CHECK(EventRing::PublishedEvents() <= 128U * 1024U);
}

void TestResourceHelpers() {
    using namespace go2cpp::debug;
    CHECK(std::strcmp(ResourceKindName(ResourceKind::kMutex), "kMutex") == 0);
    CHECK(std::strcmp(ResourceKindName(static_cast<ResourceKind>(250)), "kUnknown") == 0);
    CHECK(ParseResourceKind("kMutex") == ResourceKind::kMutex);
    CHECK(ParseResourceKind("not-a-kind") == ResourceKind::kUnknown);
    CHECK(std::strcmp(ResourceResultName(ResourceResult::kOk), "ok") == 0);
    CHECK(ResourceResultName(static_cast<ResourceResult>(250)) != nullptr);
    (void)ResourceValueDigest(42U);
    CHECK(StackSampleEvery() >= 1);
    CHECK(FiberChainSampleEvery() >= 1);
    CHECK(ResourceStackSampleEvery() >= 1);
    CHECK(ResourceChainSampleEvery() >= 1);
    CHECK(FiberStateNameForDebug(0) != nullptr);

    void* user = nullptr;
    CHECK(GetResourceReplaySink(&user) == nullptr);
    CHECK(LookupResourceAddress(kInvalidResourceId) == nullptr);

    ResetStackSamples();
    ResetFiberChains();
    ResetResourceRegistry();
    CHECK(StackSampleCount() == 0);
    CHECK(StackSampleDropped() == 0);
    CHECK(FiberChainCount() == 0);
    CHECK(FiberChainDropped() == 0);
    CHECK(ResourceAliveCount() == 0);
}

}  // namespace

int main() {
    TestEventBuffer();
    TestEventCollector();
    TestTextDump();
    TestBreakpoints();
    TestSyncProxies();
    TestServerQueries();
    TestEventRingBindings();
    TestResourceHelpers();
    if (g_failures != 0) {
        std::printf("debug api extra: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("debug api extra: all checks passed\n");
    return 0;
}
