/**
 * @file debug_dump.cpp
 * @brief 统一 dump 序列化实现（text key=value + JSON）。
 *
 * 所有函数只读取已经采集好的快照；不调用任何会改变运行时状态的接口。
 */

#include "go2cpp/debug/debug_dump.hpp"
#include "go2cpp/debug/debug_resources.hpp"
#include "go2cpp/debug/debug_server.hpp"

#include "go2cpp/json.hpp"
#include "go2cpp/platform/compiler.hpp"  // GO2CPP_CC_GCC

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <process.h>  // _getpid：Windows CRT 没有 unistd.h
#else
#include <unistd.h>
#endif

namespace go2cpp::debug {
namespace {

/// @brief 当前进程 id（Windows 走 `_getpid`，POSIX 走 `getpid`）。
long CurrentPid() noexcept {
#if defined(_WIN32)
    return static_cast<long>(::_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

std::uint64_t SteadyNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::uint64_t WallNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string HexValue(std::uint64_t value) {
    char buffer[2 + 16 + 1];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::string BoolText(bool value) { return value ? "true" : "false"; }

/// steady_clock 时间点转纳秒（timer dump 的 deadline 字段）。
std::uint64_t ToSteadyNs(
    std::chrono::steady_clock::time_point point) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            point.time_since_epoch())
            .count());
}

}  // namespace

std::string DumpEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char ch : value) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '=': out += "\\="; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

std::string JsonEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (const char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

DumpPayload DumpPayload::Unavailable(std::string reason_code) {
    DumpPayload payload;
    payload.available = false;
    payload.reason = std::move(reason_code);
    payload.text = "available=false\nreason=" + DumpEscape(payload.reason) + "\n";
    payload.json = "{\"available\":false,\"reason\":\"" +
                   JsonEscape(payload.reason) + "\"}";
    return payload;
}

TextDump& TextDump::KeyHex(std::string_view key, std::uint64_t value) {
    return Key(key, HexValue(value));
}

ConsistencyStamp BeginConsistency() noexcept {
    ConsistencyStamp stamp;
    stamp.supported = EventRing::Enabled();
    // v6：事件环已无全局 seq，用累计发布事件数作一致性探针
    // （仍单调；语义从「最后序号」变为「已发布总数」）。
    stamp.seq_start = EventRing::PublishedEvents();
    stamp.seq_end = stamp.seq_start;
    return stamp;
}

void EndConsistency(ConsistencyStamp& stamp) noexcept {
    stamp.seq_end = EventRing::PublishedEvents();
}

void AppendConsistency(TextDump& text, const ConsistencyStamp& stamp) {
    text.Key("seq_at_start", stamp.seq_start);
    text.Key("seq_at_end", stamp.seq_end);
    text.Key("changed_during_dump", stamp.Changed());
    text.Key("event_seq_supported", stamp.supported);
}

std::string JsonConsistency(const ConsistencyStamp& stamp) {
    std::string out;
    out += ",\"seq_at_start\":" + std::to_string(stamp.seq_start);
    out += ",\"seq_at_end\":" + std::to_string(stamp.seq_end);
    out += ",\"changed_during_dump\":";
    out += stamp.Changed() ? "true" : "false";
    out += ",\"event_seq_supported\":";
    out += stamp.supported ? "true" : "false";
    return out;
}

const char* GStateNameStable(GState state) noexcept {
    switch (state) {
        case GState::kNew: return "kNew";
        case GState::kRunnable: return "kRunnable";
        case GState::kRunning: return "kRunning";
        case GState::kWaiting: return "kWaiting";
        case GState::kDead: return "kDead";
        case GState::kCancelled: return "kCancelled";
        case GState::kFailed: return "kFailed";
    }
    return "kUnknown";
}

const char* MStateNameStable(MState state) noexcept {
    switch (state) {
        case MState::kIdle: return "kIdle";
        case MState::kRunning: return "kRunning";
        case MState::kBlocking: return "kBlocking";
        case MState::kParked: return "kParked";
        case MState::kStopping: return "kStopping";
        case MState::kDead: return "kDead";
    }
    return "kUnknown";
}

const char* PStateNameStable(PState state) noexcept {
    switch (state) {
        case PState::kIdle: return "kIdle";
        case PState::kRunning: return "kRunning";
        case PState::kStopping: return "kStopping";
        case PState::kDead: return "kDead";
    }
    return "kUnknown";
}

const char* FiberStateNameStable(FiberState state) noexcept {
    switch (state) {
        case FiberState::Ready: return "kReady";
        case FiberState::Running: return "kRunning";
        case FiberState::Suspended: return "kSuspended";
        case FiberState::Completed: return "kCompleted";
        case FiberState::Failed: return "kFailed";
    }
    return "kUnknown";
}

const char* SuspendReasonNameStable(SuspendReason reason) noexcept {
    switch (reason) {
        case SuspendReason::None: return "kNone";
        case SuspendReason::Yield: return "kYield";
        case SuspendReason::Park: return "kPark";
        case SuspendReason::Io: return "kIo";
        case SuspendReason::Timer: return "kTimer";
        case SuspendReason::Synchronization: return "kSynchronization";
    }
    return "kUnknown";
}

const char* WaitStateNameStable(int state) noexcept {
    switch (state) {
        case 0: return "kWaiting";
        case 1: return "kNotified";
        case 2: return "kTimedOut";
        case 3: return "kCancelled";
        default: return "kUnknown";
    }
}

DumpPayload DumpScheduler(Scheduler& scheduler, const DumpOptions& options) {
    ConsistencyStamp stamp = BeginConsistency();
    DebugScheduler proxy(scheduler);
    const SchedulerDebugSnapshot snapshot = proxy.SnapshotWith(options);
    EndConsistency(stamp);
    std::size_t local_total = 0;
    for (const auto& processor : snapshot.processors) {
        local_total += processor.queued;
    }

    TextDump text;
    text.Head("go2cpp.dump.scheduler/1");
    text.Key("consistent", "per_call");
    AppendConsistency(text, stamp);
    text.Key("steady_ns", SteadyNs());
    text.Key("wall_unix_ns", WallNs());
    text.Key("running", snapshot.running);
    text.Key("processor_count", snapshot.processor_count);
    text.Key("worker_count", snapshot.worker_count);
    text.Key("runnable_total", snapshot.runnable_total);
    text.Key("runnable_global", snapshot.runnable_global);
    text.Key("runqueue.local_total", local_total);
    text.Key("runqueue.global", snapshot.runnable_global);
    text.Key("sysmon_running", snapshot.sysmon_running);
    text.Key("sysmon_passes", snapshot.sysmon_passes);
    text.Key("metrics.task_runs", snapshot.metrics.task_runs);
    text.Key("metrics.task_completions", snapshot.metrics.task_completions);
    text.Key("metrics.fiber_resume_ns", snapshot.metrics.fiber_resume_ns);
    text.Key("metrics.local_queue_pops", snapshot.metrics.local_queue_pops);
    text.Key("metrics.steal_pops", snapshot.metrics.steal_pops);
    for (std::size_t i = 0; i < snapshot.processors.size(); ++i) {
        const auto& processor = snapshot.processors[i];
        const std::string prefix = "processor." + std::to_string(i) + ".";
        text.Key(prefix + "id", processor.id);
        text.Key(prefix + "state", PStateNameStable(processor.state));
        text.Key(prefix + "queued", processor.queued);
    }
    for (std::size_t i = 0; i < snapshot.machines.size(); ++i) {
        const auto& machine = snapshot.machines[i];
        const std::string prefix = "machine." + std::to_string(i) + ".";
        text.Key(prefix + "id", machine.id);
        text.Key(prefix + "state", MStateNameStable(machine.state));
        text.Key(prefix + "processor", machine.processor);
        text.Key(prefix + "processor_detached", machine.processor_detached);
        text.Key(prefix + "blocking_task", machine.blocking_task);
        text.Key(prefix + "long_syscall_count", machine.long_syscall_count);
        text.Key(prefix + "replacement", machine.replacement);
        text.Key(prefix + "affinity_hits", machine.affinity_hits);
        text.Key(prefix + "affinity_misses", machine.affinity_misses);
    }
    for (std::size_t i = 0; i < snapshot.tasks.size(); ++i) {
        const auto& task = snapshot.tasks[i];
        const std::string prefix = "task." + std::to_string(i) + ".";
        text.Key(prefix + "id", task.id);
        text.Key(prefix + "state", GStateNameStable(task.state));
        text.Key(prefix + "queued", task.queued);
        text.Key(prefix + "started", task.started);
        text.Key(prefix + "last_processor_id", task.last_processor_id);
        text.Key(prefix + "task_class", task.task_class);
        text.Key(prefix + "failed", task.failed);
        text.Key(prefix + "cancellation_requested", task.cancellation_requested);
    }

    std::string json =
        "{\"schema\":\"go2cpp.dump.scheduler/1\",\"version\":1";
    json += ",\"consistent\":\"per_call\"";
    json += JsonConsistency(stamp);
    json += ",\"steady_ns\":" + std::to_string(SteadyNs());
    json += ",\"wall_unix_ns\":" + std::to_string(WallNs());
    json += ",\"running\":" + BoolText(snapshot.running);
    json += ",\"processor_count\":" + std::to_string(snapshot.processor_count);
    json += ",\"worker_count\":" + std::to_string(snapshot.worker_count);
    json += ",\"runnable_total\":" + std::to_string(snapshot.runnable_total);
    json += ",\"runnable_global\":" + std::to_string(snapshot.runnable_global);
    json += ",\"runqueue\":{\"local_total\":" + std::to_string(local_total) +
            ",\"global\":" + std::to_string(snapshot.runnable_global) + "}";
    json += ",\"sysmon_running\":" + BoolText(snapshot.sysmon_running);
    json += ",\"sysmon_passes\":" + std::to_string(snapshot.sysmon_passes);
    json += ",\"metrics\":{\"task_runs\":" +
            std::to_string(snapshot.metrics.task_runs) +
            ",\"task_completions\":" +
            std::to_string(snapshot.metrics.task_completions) +
            ",\"fiber_resume_ns\":" +
            std::to_string(snapshot.metrics.fiber_resume_ns) +
            ",\"local_queue_pops\":" +
            std::to_string(snapshot.metrics.local_queue_pops) +
            ",\"steal_pops\":" +
            std::to_string(snapshot.metrics.steal_pops) + "}";
    json += ",\"processors\":[";
    for (std::size_t i = 0; i < snapshot.processors.size(); ++i) {
        if (i != 0) {
            json += ',';
        }
        const auto& processor = snapshot.processors[i];
        json += "{\"id\":" + std::to_string(processor.id);
        json += ",\"state\":\"";
        json += PStateNameStable(processor.state);
        json += "\",\"queued\":" + std::to_string(processor.queued) + "}";
    }
    json += "],\"machines\":[";
    for (std::size_t i = 0; i < snapshot.machines.size(); ++i) {
        if (i != 0) {
            json += ',';
        }
        const auto& machine = snapshot.machines[i];
        json += "{\"id\":" + std::to_string(machine.id);
        json += ",\"state\":\"";
        json += MStateNameStable(machine.state);
        json += "\",\"processor\":" + std::to_string(machine.processor);
        json += ",\"processor_detached\":" +
                BoolText(machine.processor_detached);
        json += ",\"blocking_task\":" + std::to_string(machine.blocking_task);
        json += ",\"long_syscall_count\":" +
                std::to_string(machine.long_syscall_count);
        json += ",\"replacement\":" + BoolText(machine.replacement);
        json += ",\"affinity_hits\":" +
                std::to_string(machine.affinity_hits);
        json += ",\"affinity_misses\":" +
                std::to_string(machine.affinity_misses) + "}";
    }
    json += "],\"tasks\":[";
    for (std::size_t i = 0; i < snapshot.tasks.size(); ++i) {
        if (i != 0) {
            json += ',';
        }
        const auto& task = snapshot.tasks[i];
        json += "{\"id\":" + std::to_string(task.id);
        json += ",\"state\":\"";
        json += GStateNameStable(task.state);
        json += "\",\"queued\":" + BoolText(task.queued);
        json += ",\"started\":" + BoolText(task.started);
        json += ",\"last_processor_id\":" +
                std::to_string(task.last_processor_id);
        json += ",\"task_class\":" + std::to_string(task.task_class);
        json += ",\"failed\":" + BoolText(task.failed);
        json += ",\"cancellation_requested\":" +
                BoolText(task.cancellation_requested) + "}";
    }
    json += "]}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpFiber(const Fiber& fiber) {
    const FiberContextFrame frame = fiber.debug_info();
    const FiberStackDebugSnapshot stack = fiber.debug_stack();

    TextDump text;
    text.Head("go2cpp.dump.fiber/1");
    text.Key("id", stack.id);
    text.Key("state", FiberStateNameStable(stack.state));
    text.Key("suspend_reason", SuspendReasonNameStable(stack.suspend_reason));
    text.Key("parent_id", stack.parent_id);
    text.Key("active_parent_id", stack.active_parent_id);
    text.Key("nesting_depth", stack.nesting_depth);
    text.Key("managed", frame.execution.managed);
    text.Key("task_id", frame.execution.task_id);
    text.Key("machine_id", frame.execution.machine_id);
    text.Key("processor_id", frame.execution.processor_id);
    text.Key("has_stack", stack.has_stack);
    text.Key("growable", stack.growable);
    text.Key("requested_bytes", stack.requested_bytes);
    text.Key("reserve_bytes", stack.reserve_bytes);
    text.Key("usable_bytes", stack.usable_bytes);
    text.KeyHex("mapping_base", stack.mapping_base);
    text.KeyHex("mapping_top", stack.mapping_top);
    text.KeyHex("committed_begin", stack.committed_begin);
    text.KeyHex("current_sp", stack.current_sp);

    std::string json = "{\"schema\":\"go2cpp.dump.fiber/1\",\"version\":1";
    json += ",\"id\":" + std::to_string(stack.id);
    json += ",\"state\":\"";
    json += FiberStateNameStable(stack.state);
    json += "\",\"suspend_reason\":\"";
    json += SuspendReasonNameStable(stack.suspend_reason);
    json += "\",\"parent_id\":" + std::to_string(stack.parent_id);
    json += ",\"active_parent_id\":" +
            std::to_string(stack.active_parent_id);
    json += ",\"nesting_depth\":" + std::to_string(stack.nesting_depth);
    json += ",\"managed\":" + BoolText(frame.execution.managed);
    json += ",\"task_id\":" + std::to_string(frame.execution.task_id);
    json += ",\"machine_id\":" + std::to_string(frame.execution.machine_id);
    json += ",\"processor_id\":" +
            std::to_string(frame.execution.processor_id);
    json += ",\"has_stack\":" + BoolText(stack.has_stack);
    json += ",\"growable\":" + BoolText(stack.growable);
    json += ",\"requested_bytes\":" + std::to_string(stack.requested_bytes);
    json += ",\"reserve_bytes\":" + std::to_string(stack.reserve_bytes);
    json += ",\"usable_bytes\":" + std::to_string(stack.usable_bytes);
    json += ",\"mapping_base\":\"" + HexValue(stack.mapping_base) + "\"";
    json += ",\"mapping_top\":\"" + HexValue(stack.mapping_top) + "\"";
    json += ",\"committed_begin\":\"" + HexValue(stack.committed_begin) + "\"";
    json += ",\"current_sp\":\"" + HexValue(stack.current_sp) + "\"}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpChannel(const ChannelDebugSnapshot& snapshot) {
    TextDump text;
    text.Head("go2cpp.dump.channel/1");
    text.Key("capacity", snapshot.capacity);
    text.Key("length", snapshot.length);
    text.Key("closed", snapshot.closed);
    text.Key("send_waiters", snapshot.send_waiters);
    text.Key("recv_waiters", snapshot.recv_waiters);
    text.Key("select_senders", snapshot.select_senders);
    text.Key("select_receivers", snapshot.select_receivers);
    text.Key("change_waiters", snapshot.change_waiters);
    text.Key("generation", snapshot.generation);

    std::string json = "{\"schema\":\"go2cpp.dump.channel/1\",\"version\":1";
    json += ",\"capacity\":" + std::to_string(snapshot.capacity);
    json += ",\"length\":" + std::to_string(snapshot.length);
    json += ",\"closed\":" + BoolText(snapshot.closed);
    json += ",\"send_waiters\":" + std::to_string(snapshot.send_waiters);
    json += ",\"recv_waiters\":" + std::to_string(snapshot.recv_waiters);
    json += ",\"select_senders\":" + std::to_string(snapshot.select_senders);
    json += ",\"select_receivers\":" +
            std::to_string(snapshot.select_receivers);
    json += ",\"change_waiters\":" + std::to_string(snapshot.change_waiters);
    json += ",\"generation\":" + std::to_string(snapshot.generation) + "}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpParkingCondition(
    const core::ParkingCondition& condition) {
    const core::ParkingConditionDebugSnapshot snapshot =
        condition.DebugSnapshot();
    TextDump text;
    text.Head("go2cpp.dump.parking_condition/1");
    text.Key("waiters", snapshot.waiters);
    text.Key("native_waiters", snapshot.native_waiters);
    text.Key("fiber_waiters", snapshot.fiber_waiters);
    text.Key("waiting_nodes", snapshot.waiting_nodes);
    text.Key("notified_nodes", snapshot.notified_nodes);
    text.Key("broadcast_seq", snapshot.broadcast_seq);
    text.Key("broadcast_waiters", snapshot.broadcast_waiters);
    for (std::size_t i = 0; i < snapshot.nodes.size(); ++i) {
        const auto& node = snapshot.nodes[i];
        const std::string prefix = "node." + std::to_string(i) + ".";
        text.Key(prefix + "index", node.index);
        text.Key(prefix + "native", node.native);
        text.Key(prefix + "state", WaitStateNameStable(node.state));
    }

    std::string json =
        "{\"schema\":\"go2cpp.dump.parking_condition/1\",\"version\":1";
    json += ",\"waiters\":" + std::to_string(snapshot.waiters);
    json += ",\"native_waiters\":" + std::to_string(snapshot.native_waiters);
    json += ",\"fiber_waiters\":" + std::to_string(snapshot.fiber_waiters);
    json += ",\"waiting_nodes\":" + std::to_string(snapshot.waiting_nodes);
    json += ",\"notified_nodes\":" + std::to_string(snapshot.notified_nodes);
    json += ",\"broadcast_seq\":" + std::to_string(snapshot.broadcast_seq);
    json += ",\"broadcast_waiters\":" +
            std::to_string(snapshot.broadcast_waiters);
    json += ",\"nodes\":[";
    for (std::size_t i = 0; i < snapshot.nodes.size(); ++i) {
        if (i != 0) {
            json += ',';
        }
        const auto& node = snapshot.nodes[i];
        json += "{\"index\":" + std::to_string(node.index);
        json += ",\"native\":" + BoolText(node.native);
        json += ",\"state\":\"";
        json += WaitStateNameStable(node.state);
        json += "\"}";
    }
    json += "]}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpMutex(const sync::Mutex& mutex) {
    const sync::MutexDebugSnapshot snapshot = mutex.DebugSnapshotInternal();
    TextDump text;
    text.Head("go2cpp.dump.mutex/1");
    text.Key("held", snapshot.held);
    text.Key("has_waiters", snapshot.has_waiters);
    text.Key("waiters", snapshot.waiters);
    text.Key("native_waiters", snapshot.native_waiters);
    text.Key("fiber_waiters", snapshot.fiber_waiters);
    text.KeyHex("state_bits", snapshot.state_bits);
    text.Key("locked", snapshot.locked);
    text.Key("waiter_flag", snapshot.waiter_flag);
    text.Key("starving", snapshot.starving);
    text.Key("woken", snapshot.woken);
    text.Key("owner_gid", snapshot.owner_gid);
    text.Key("owner_known", snapshot.owner_known);

    std::string json = "{\"schema\":\"go2cpp.dump.mutex/1\",\"version\":1";
    json += ",\"held\":" + BoolText(snapshot.held);
    json += ",\"has_waiters\":" + BoolText(snapshot.has_waiters);
    json += ",\"waiters\":" + std::to_string(snapshot.waiters);
    json += ",\"native_waiters\":" + std::to_string(snapshot.native_waiters);
    json += ",\"fiber_waiters\":" + std::to_string(snapshot.fiber_waiters);
    json += ",\"state_bits\":\"" + HexValue(snapshot.state_bits) + "\"";
    json += ",\"locked\":" + BoolText(snapshot.locked);
    json += ",\"waiter_flag\":" + BoolText(snapshot.waiter_flag);
    json += ",\"starving\":" + BoolText(snapshot.starving);
    json += ",\"woken\":" + BoolText(snapshot.woken);
    json += ",\"owner_gid\":" + std::to_string(snapshot.owner_gid);
    json += ",\"owner_known\":" + BoolText(snapshot.owner_known) + "}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpConditionVariable(const sync::ConditionVariable& condition) {
    const sync::ConditionVariableDebugSnapshot snapshot =
        condition.DebugSnapshotInternal();
    TextDump text;
    text.Head("go2cpp.dump.condition_variable/1");
    text.Key("waiters", snapshot.waiters);

    std::string json =
        "{\"schema\":\"go2cpp.dump.condition_variable/1\",\"version\":1";
    json += ",\"waiters\":" + std::to_string(snapshot.waiters) + "}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpIOManager(io::IOManager& manager) {
    ConsistencyStamp stamp = BeginConsistency();
    const io::IOManagerDebugSnapshot snapshot = manager.DebugSnapshot();
    EndConsistency(stamp);
    TextDump text;
    text.Head("go2cpp.dump.io/1");
    text.Key("consistent", "per_call");
    AppendConsistency(text, stamp);
    text.Key("running", snapshot.running);
    text.Key("accepting", snapshot.accepting);
    text.Key("worker_polling", snapshot.worker_polling);
    text.Key("fd_slots", snapshot.fd_slots);
    text.Key("slots_with_waiters", snapshot.slots_with_waiters);
    text.Key("epoll_registered", snapshot.epoll_registered);
    text.Key("reader_waiters", snapshot.reader_waiters);
    text.Key("writer_waiters", snapshot.writer_waiters);
    text.Key("pending_read", snapshot.pending_read);
    text.Key("pending_write", snapshot.pending_write);
    text.Key("timers", snapshot.timers);
    text.Key("scheduler_runnable", snapshot.scheduler_runnable);
    text.Key("scheduler_workers", snapshot.scheduler_workers);
    text.Key("event_ring_enabled", EventRing::Enabled());

    std::string json = "{\"schema\":\"go2cpp.dump.io/1\",\"version\":1";
    json += ",\"consistent\":\"per_call\"";
    json += JsonConsistency(stamp);
    json += ",\"running\":" + BoolText(snapshot.running);
    json += ",\"accepting\":" + BoolText(snapshot.accepting);
    json += ",\"worker_polling\":" + BoolText(snapshot.worker_polling);
    json += ",\"fd_slots\":" + std::to_string(snapshot.fd_slots);
    json += ",\"slots_with_waiters\":" +
            std::to_string(snapshot.slots_with_waiters);
    json += ",\"epoll_registered\":" +
            std::to_string(snapshot.epoll_registered);
    json += ",\"reader_waiters\":" + std::to_string(snapshot.reader_waiters);
    json += ",\"writer_waiters\":" + std::to_string(snapshot.writer_waiters);
    json += ",\"pending_read\":" + std::to_string(snapshot.pending_read);
    json += ",\"pending_write\":" + std::to_string(snapshot.pending_write);
    json += ",\"timers\":" + std::to_string(snapshot.timers);
    json += ",\"scheduler_runnable\":" +
            std::to_string(snapshot.scheduler_runnable);
    json += ",\"scheduler_workers\":" +
            std::to_string(snapshot.scheduler_workers);
    json += ",\"event_ring_enabled\":" + BoolText(EventRing::Enabled()) + "}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}


DumpPayload DumpTimer(const core::TimerService& service) {
    ConsistencyStamp stamp = BeginConsistency();
    const core::TimerDebugSnapshot snapshot = service.DebugSnapshot();
    EndConsistency(stamp);

    // 事件环里的 timer 事件（最近 8 条）：SUBSCRIBE 的文本行只有 7 列，
    // 这里给出 timer_id/kind/deadline_ns/source_gid 的语义视图，
    // 让 DUMP timer 一处就能核对事件字段。
    std::vector<EventRecord> recent_timer_events;
    if (EventRing::Enabled()) {
        for (const auto& event : EventRing::Snapshot(0)) {
            const auto code = static_cast<SchedEventCode>(event.code);
            if (code == SchedEventCode::kTimerArm ||
                code == SchedEventCode::kTimerFire ||
                code == SchedEventCode::kTimerCancel ||
                code == SchedEventCode::kTimerReschedule) {
                recent_timer_events.push_back(event);
            }
        }
        if (recent_timer_events.size() > 8U) {
            recent_timer_events.erase(recent_timer_events.begin(),
                                      recent_timer_events.end() - 8);
        }
    }

    const std::uint64_t captured_ns = ToSteadyNs(snapshot.captured_at);
    const std::uint64_t next_ns =
        snapshot.next_deadline ? ToSteadyNs(*snapshot.next_deadline) : 0;
    const std::uint64_t relative_ns =
        snapshot.next_deadline && next_ns > captured_ns
            ? next_ns - captured_ns
            : 0;

    TextDump text;
    text.Head("go2cpp.dump.timer/1");
    text.Key("consistent", "per_call");
    AppendConsistency(text, stamp);
    text.Key("steady_ns", SteadyNs());
    text.Key("captured_at_ns", captured_ns);
    text.Key("dump_seq", snapshot.seq);
    text.Key("active", static_cast<std::uint64_t>(snapshot.active));
    text.Key("next_deadline_ns", next_ns);
    text.Key("next_deadline_in_ns", relative_ns);
    text.Key("armed_total", snapshot.armed_total);
    text.Key("stats.fired", snapshot.fired);
    text.Key("stats.cancelled", snapshot.cancelled);
    text.Key("stats.rescheduled", snapshot.rescheduled);
    text.Key("stats.completed", snapshot.completed);
    text.Key("stats.failed", snapshot.failed);
    text.Key("source.count",
             static_cast<std::uint64_t>(core::kTimerSourceCount));
    for (std::size_t index = 0; index < snapshot.sources.size(); ++index) {
        const auto source = static_cast<core::TimerSource>(index);
        const std::string prefix =
            std::string("source.") + core::TimerSourceName(source) + ".";
        const auto& stats = snapshot.sources[index];
        text.Key(prefix + "active", stats.active);
        text.Key(prefix + "armed", stats.armed);
        text.Key(prefix + "fired", stats.fired);
        text.Key(prefix + "cancelled", stats.cancelled);
        text.Key(prefix + "rescheduled", stats.rescheduled);
        text.Key(prefix + "completed", stats.completed);
        text.Key(prefix + "failed", stats.failed);
    }
    text.Key("running", snapshot.running);
    text.Key("stopping", snapshot.stopping);
    text.Key("thread.joinable", snapshot.thread_joinable);
    text.KeyHex("thread.id", snapshot.thread_id);
    text.Key("thread.state",
             core::TimerThreadStateName(snapshot.thread_state));
    text.Key("thread.wait_wakeups", snapshot.background_wait_wakeups);
    text.Key("event_ring_supported", snapshot.event_ring_supported);
    text.Key("timer_events.count",
             static_cast<std::uint64_t>(recent_timer_events.size()));
    for (std::size_t index = 0; index < recent_timer_events.size(); ++index) {
        const auto& event = recent_timer_events[index];
        const std::string prefix =
            "timer_event." + std::to_string(index) + ".";
        text.Key(prefix + "code",
                 SchedEventCodeName(
                     static_cast<SchedEventCode>(event.code)));
        text.Key(prefix + "seq", event.seq);
        text.Key(prefix + "timer_id", event.gid);
        text.Key(prefix + "kind", event.arg3);
        text.Key(prefix + "deadline_ns", event.arg2);
        text.Key(prefix + "source_gid", event.arg4);
    }

    std::string json = "{\"schema\":\"go2cpp.dump.timer/1\",\"version\":1";
    json += ",\"consistent\":\"per_call\"";
    json += JsonConsistency(stamp);
    json += ",\"steady_ns\":" + std::to_string(SteadyNs());
    json += ",\"captured_at_ns\":" + std::to_string(captured_ns);
    json += ",\"dump_seq\":" + std::to_string(snapshot.seq);
    json += ",\"active\":" + std::to_string(snapshot.active);
    json += ",\"next_deadline_ns\":" + std::to_string(next_ns);
    json += ",\"next_deadline_in_ns\":" + std::to_string(relative_ns);
    json += ",\"armed_total\":" + std::to_string(snapshot.armed_total);
    json += ",\"stats\":{\"fired\":" + std::to_string(snapshot.fired) +
            ",\"cancelled\":" + std::to_string(snapshot.cancelled) +
            ",\"rescheduled\":" + std::to_string(snapshot.rescheduled) +
            ",\"completed\":" + std::to_string(snapshot.completed) +
            ",\"failed\":" + std::to_string(snapshot.failed) + "}";
    json += ",\"source_count\":" +
            std::to_string(static_cast<std::uint64_t>(
                core::kTimerSourceCount));
    json += ",\"sources\":{";
    for (std::size_t index = 0; index < snapshot.sources.size(); ++index) {
        if (index != 0) {
            json += ',';
        }
        const auto source = static_cast<core::TimerSource>(index);
        const auto& stats = snapshot.sources[index];
        json += "\"";
        json += core::TimerSourceName(source);
        json += "\":{\"active\":" + std::to_string(stats.active);
        json += ",\"armed\":" + std::to_string(stats.armed);
        json += ",\"fired\":" + std::to_string(stats.fired);
        json += ",\"cancelled\":" + std::to_string(stats.cancelled);
        json += ",\"rescheduled\":" + std::to_string(stats.rescheduled);
        json += ",\"completed\":" + std::to_string(stats.completed);
        json += ",\"failed\":" + std::to_string(stats.failed) + "}";
    }
    json += "}";
    json += ",\"running\":" + BoolText(snapshot.running);
    json += ",\"stopping\":" + BoolText(snapshot.stopping);
    json += ",\"thread\":{\"joinable\":" +
            BoolText(snapshot.thread_joinable);
    json += ",\"id\":\"" + HexValue(snapshot.thread_id) + "\"";
    json += ",\"state\":\"";
    json += core::TimerThreadStateName(snapshot.thread_state);
    json += "\",\"wait_wakeups\":" +
            std::to_string(snapshot.background_wait_wakeups) + "}";
    json += ",\"event_ring_supported\":" +
            BoolText(snapshot.event_ring_supported);
    json += ",\"timer_events\":{\"count\":" +
            std::to_string(recent_timer_events.size()) + ",\"recent\":[";
    for (std::size_t index = 0; index < recent_timer_events.size(); ++index) {
        if (index != 0) {
            json += ',';
        }
        const auto& event = recent_timer_events[index];
        json += "{\"code\":\"";
        json += SchedEventCodeName(
            static_cast<SchedEventCode>(event.code));
        json += "\",\"seq\":" + std::to_string(event.seq);
        json += ",\"timer_id\":" + std::to_string(event.gid);
        json += ",\"kind\":" + std::to_string(event.arg3);
        json += ",\"deadline_ns\":" + std::to_string(event.arg2);
        json += ",\"source_gid\":" + std::to_string(event.arg4);
        json += "}";
    }
    json += "]}}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

DumpPayload DumpEvents(std::size_t max) {
    DumpPayload payload;
    payload.text = EventRing::DumpText(max);
    payload.json = EventRing::DumpJson(max);
    return payload;
}

DumpPayload DumpRuntimeInfo() {
    ConsistencyStamp stamp = BeginConsistency();
    // 顺序修正（A4 P1）：先取字段快照、再 EndConsistency、最后构造 text/JSON。
    // 旧实现把 EndConsistency 放在追加之后，seq_at_end 恒等于 seq_at_start，
    // changed_during_dump 永远 false——并发有事件时仍报「无变化」。
    const std::int64_t pid = static_cast<std::int64_t>(CurrentPid());
    const bool enabled = EventRing::Enabled();
    const std::uint64_t threads = static_cast<std::uint64_t>(EventRing::ThreadCount());
    const std::uint64_t dropped = static_cast<std::uint64_t>(EventRing::DroppedThreads());
    EndConsistency(stamp);

    TextDump text;
    text.Head("go2cpp.dump.runtime/1");
    text.Key("consistent", "per_call");
    AppendConsistency(text, stamp);
    text.Key("pid", pid);
    text.Key("debug_dump_enabled", enabled);
    text.Key("event_ring_enabled", enabled);
    text.Key("event_ring_threads", static_cast<std::int64_t>(threads));
    text.Key("event_ring_dropped_threads", static_cast<std::int64_t>(dropped));

    std::string json = "{\"schema\":\"go2cpp.dump.runtime/1\",\"version\":1";
    json += ",\"consistent\":\"per_call\"";
    json += JsonConsistency(stamp);
    json += ",\"pid\":" + std::to_string(pid);
    json += ",\"debug_dump_enabled\":" + BoolText(enabled);
    json += ",\"event_ring_enabled\":" + BoolText(enabled);
    json += ",\"event_ring_threads\":" + std::to_string(threads);
    json += ",\"event_ring_dropped_threads\":" + std::to_string(dropped) + "}";

    DumpPayload payload;
    payload.text = text.Take();
    payload.json = std::move(json);
    return payload;
}

bool WriteDumpFile(const std::string& path, const DumpPayload& payload,
                   bool json, std::string* error) {
    const std::string& content = json ? payload.json : payload.text;
    const std::string temporary = path + ".tmp";
    {
        std::FILE* file = std::fopen(temporary.c_str(), "wb");
        if (file == nullptr) {
            if (error != nullptr) {
                *error = "cannot open " + temporary + ": " +
                         std::strerror(errno);
            }
            return false;
        }
        const std::size_t written =
            std::fwrite(content.data(), 1, content.size(), file);
        const bool ok = written == content.size() && std::fflush(file) == 0;
        std::fclose(file);
        if (!ok) {
            if (error != nullptr) {
                *error = "write failed for " + temporary + ": " +
                         std::strerror(errno);
            }
            (void)std::remove(temporary.c_str());
            return false;
        }
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        // 9p / 某些网络文件系统不支持 rename；退化为直接覆盖，并在
        // error 里如实记录（调用方仍能拿到完整文件）。
        std::FILE* file = std::fopen(path.c_str(), "wb");
        if (file == nullptr) {
            if (error != nullptr) {
                *error = "rename failed and cannot open " + path + ": " +
                         std::strerror(errno);
            }
            (void)std::remove(temporary.c_str());
            return false;
        }
        const std::size_t written =
            std::fwrite(content.data(), 1, content.size(), file);
        std::fclose(file);
        (void)std::remove(temporary.c_str());
        if (written != content.size()) {
            if (error != nullptr) {
                *error = "fallback write failed for " + path;
            }
            return false;
        }
    }
    return true;
}



// ---------------------------------------------------------------------------
// Agent 可读视图（JSON 优先；字段稳定）
//
// 所有视图只消费 `EventRing::Snapshot()` 与调用方已经采集好的组件 JSON，
// 不调用会改变运行时状态的接口。窗口内的事件受环形容量限制，`window.gaps`
// 与 `window.total_published` 如实标注截断；进程级累计次数见 `totals`。
// ---------------------------------------------------------------------------

namespace {

/// 把组件 JSON 解析进调用方的 `Document`（只读视图，不建 DOM 树）。
/// 空文本或解析失败时 `document` 保持/回到空（`Root().IsNull()`），与旧的
/// 「返回空对象」语义等价（后续 Find/IsObject 都得到「不存在」）。
void ParseViewInto(const std::string& text, json::Document& document) {
    if (text.empty()) {
        return;
    }
    ErrorPtr error;
    (void)json::Parser{}.Parse(text, document, error);
}

bool IsTimerEventCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kTimerArm:
        case SchedEventCode::kTimerFire:
        case SchedEventCode::kTimerCancel:
        case SchedEventCode::kTimerReschedule:
            return true;
        default:
            return false;
    }
}

bool IsWakeEventCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kWakeEnqueued:
        case SchedEventCode::kWakePending:
        case SchedEventCode::kWakeRejected:
        case SchedEventCode::kWakeBatch:
            return true;
        default:
            return false;
    }
}

bool IsParkEventCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kParkEnter:
        case SchedEventCode::kParkReturn:
        case SchedEventCode::kParkRejected:
            return true;
        default:
            return false;
    }
}

bool IsGEventCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kGCreated:
        case SchedEventCode::kGStarted:
        case SchedEventCode::kGResumed:
        case SchedEventCode::kGCompleted:
        case SchedEventCode::kGFailed:
        case SchedEventCode::kGCancelled:
            return true;
        default:
            return false;
    }
}

bool IsSchedulerFlowCode(SchedEventCode code) noexcept {
    if (IsParkEventCode(code) || IsWakeEventCode(code) || IsGEventCode(code)) {
        return true;
    }
    switch (code) {
        case SchedEventCode::kEnqueue:
        case SchedEventCode::kEnqueueRejected:
        case SchedEventCode::kRequeueWorker:
        case SchedEventCode::kRequeueProcessor:
        case SchedEventCode::kRunQueuePush:
        case SchedEventCode::kRunQueuePop:
        case SchedEventCode::kRunQueueClaimOk:
        case SchedEventCode::kRunQueueClaimFail:
        case SchedEventCode::kStealOk:
        case SchedEventCode::kStealFail:
        case SchedEventCode::kWorkerPark:
        case SchedEventCode::kWorkerUnpark:
        case SchedEventCode::kSysmonPass:
        case SchedEventCode::kTimerEnqueue:
        case SchedEventCode::kThreadStart:
        case SchedEventCode::kThreadStop:
        case SchedEventCode::kSchedulerStart:
        case SchedEventCode::kSchedulerStop:
            return true;
        default:
            return false;
    }
}

bool IsPrimitiveCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kMutexLock:
        case SchedEventCode::kMutexUnlock:
        case SchedEventCode::kMutexFastLock:
        case SchedEventCode::kChannelSend:
        case SchedEventCode::kChannelRecv:
        case SchedEventCode::kChannelWake:
        case SchedEventCode::kChannelSendOk:
        case SchedEventCode::kChannelRecvOk:
        case SchedEventCode::kChannelSelectEnter:
        case SchedEventCode::kChannelSelect:
        case SchedEventCode::kPCWait:
        case SchedEventCode::kPCNotify:
        case SchedEventCode::kPCNotifyAll:
        case SchedEventCode::kTimerCallback:
        case SchedEventCode::kIoWait:
        case SchedEventCode::kIoWake:
        case SchedEventCode::kIoWakeBatch:
            return true;
        default:
            return false;
    }
}

/// 事件的可读详情（给 agent 直接读，不需要再查事件码语义）。
std::string EventDetail(SchedEventCode code, const EventRecord& event) {
    const auto primitive = PrimitiveReasonName(
        static_cast<PrimitiveReasonCode>(event.arg3));
    switch (code) {
        case SchedEventCode::kParkEnter:
            return std::string("suspend=") +
                   SuspendReasonNameStable(
                       static_cast<SuspendReason>(event.arg2)) +
                   " primitive=" + primitive;
        case SchedEventCode::kParkReturn:
            return event.arg2 == 0 ? "returned-cancelled" : "returned";
        case SchedEventCode::kParkRejected:
            return "rejected reason=" + std::to_string(event.arg2);
        case SchedEventCode::kWakeEnqueued:
            return std::string("wake-enqueued reason=") + primitive;
        case SchedEventCode::kWakePending:
            return std::string("wake-pending reason=") + primitive;
        case SchedEventCode::kWakeRejected:
            return std::string("wake-rejected reason=") + primitive;
        case SchedEventCode::kEnqueue:
            return "enqueue-request";
        case SchedEventCode::kEnqueueRejected:
            return "enqueue-rejected reason=" + std::to_string(event.arg2);
        case SchedEventCode::kRunQueuePush:
            return event.arg2 == kGlobalQueueTag
                       ? "push global"
                       : "push P=" + std::to_string(event.arg2);
        case SchedEventCode::kRunQueuePop:
            return event.arg2 == kGlobalQueueTag
                       ? "pop global"
                       : "pop P=" + std::to_string(event.arg2);
        case SchedEventCode::kRunQueueClaimOk:
            return "claim-ok";
        case SchedEventCode::kRunQueueClaimFail:
            return "claim-fail";
        case SchedEventCode::kStealOk:
            return "steal-ok victim-P=" + std::to_string(event.arg2);
        case SchedEventCode::kStealFail:
            return "steal-fail scanned=" + std::to_string(event.arg2);
        case SchedEventCode::kWorkerPark:
            return "M-park P=" + std::to_string(event.arg2);
        case SchedEventCode::kWorkerUnpark:
            return event.arg2 == 1 ? "M-unpark work"
                 : event.arg2 == 2 ? "M-unpark stopping"
                                   : "M-unpark timeout";
        case SchedEventCode::kSysmonPass:
            return "sysmon-pass #" + std::to_string(event.arg2);
        case SchedEventCode::kGCreated:
            return "created";
        case SchedEventCode::kGStarted:
            return "started M=" + std::to_string(event.arg2);
        case SchedEventCode::kGResumed:
            return "resumed M=" + std::to_string(event.arg2);
        case SchedEventCode::kGCompleted:
            return "completed";
        case SchedEventCode::kGFailed:
            return "failed";
        case SchedEventCode::kGCancelled:
            return "cancelled";
        case SchedEventCode::kMutexLock:
            return "mutex-contended";
        case SchedEventCode::kMutexUnlock:
            return "mutex-unlock+wake";
        case SchedEventCode::kMutexFastLock:
            return "mutex-fast-lock";
        case SchedEventCode::kChannelSend:
            return "channel-send-block cap=" + std::to_string(event.arg2);
        case SchedEventCode::kChannelRecv:
            return "channel-recv-block cap=" + std::to_string(event.arg2);
        case SchedEventCode::kChannelWake:
            return event.arg2 == 1 ? "channel-wake sender" : "channel-wake receiver";
        case SchedEventCode::kChannelSendOk:
            return "channel-send-immediate cap=" + std::to_string(event.arg2);
        case SchedEventCode::kChannelRecvOk:
            return "channel-recv-immediate cap=" + std::to_string(event.arg2);
        case SchedEventCode::kChannelSelectEnter:
            return "select-enter cases=" + std::to_string(event.arg2);
        case SchedEventCode::kChannelSelect:
            return event.arg2 == kNoSelectCase
                       ? "select-none"
                       : "select-case=" + std::to_string(event.arg2);
        case SchedEventCode::kPCWait:
            return "pc-wait";
        case SchedEventCode::kPCNotify:
            return "pc-notify";
        case SchedEventCode::kPCNotifyAll:
            return "pc-notify-all n=" + std::to_string(event.arg2);
        case SchedEventCode::kTimerArm:
            return "timer-arm deadline_ns=" + std::to_string(event.arg2);
        case SchedEventCode::kTimerFire:
            return "timer-fire deadline_ns=" + std::to_string(event.arg2);
        case SchedEventCode::kTimerCancel:
            return "timer-cancel";
        case SchedEventCode::kTimerReschedule:
            return "timer-reschedule deadline_ns=" + std::to_string(event.arg2);
        case SchedEventCode::kTimerCallback:
            return "timer-callback timer_id=" + std::to_string(event.arg2);
        case SchedEventCode::kTimerEnqueue:
            return "timer-G-enqueued";
        case SchedEventCode::kIoWait:
            return "io-wait fd=" + std::to_string(event.arg2);
        case SchedEventCode::kIoWake:
            return "io-wake fd=" + std::to_string(event.arg2);
        default:
            return SchedEventCodeName(code);
    }
}

/// 只写事件字段（不包 `{}`）：`WriteEvent` 与时间线视图都会追加字段。
void WriteEventFields(json::JsonBuilder& item, const EventRecord& event) {
    const auto code = static_cast<SchedEventCode>(event.code);
    item.Key("seq").Uint(event.seq);
    item.Key("ts_ns").Uint(event.ts_ns);
    item.Key("thread_id").Uint(event.thread_id);
    item.Key("tid").Uint(event.tid);
    if (event.pid == kInvalidProcessorId) {
        item.Key("pid").Null();
    } else {
        item.Key("pid").Uint(event.pid);
    }
    item.Key("code").String(SchedEventCodeName(code));
    item.Key("code_value").Uint(event.code);
    item.Key("gid").Uint(event.gid);
    item.Key("arg2").Uint(event.arg2);
    item.Key("arg3").Uint(event.arg3);
    item.Key("arg4").Uint(event.arg4);
    const bool has_primitive =
        code == SchedEventCode::kParkEnter || IsWakeEventCode(code);
    item.Key("primitive_reason")
        .String(has_primitive
                    ? PrimitiveReasonName(static_cast<PrimitiveReasonCode>(event.arg3))
                    : "");
    item.Key("park_context").Uint(code == SchedEventCode::kParkEnter ? event.arg4 : 0);
    item.Key("critical").Bool(SchedEventCodeIsCritical(code));
    item.Key("resource_id").Uint(event.resource_id);
    item.Key("target_gid").Uint(event.target_gid);
    item.Key("result").Uint(event.result);
    item.Key("result_name")
        .String(ResourceResultName(static_cast<ResourceResult>(event.result)));
    item.Key("waiter_depth").Uint(event.waiters);
    item.Key("value").Uint(event.value);
    item.Key("value_known").Bool((event.flags & kResourceFlagValueKnown) != 0U);
    item.Key("stack_id").Uint(event.stack_id);
    item.Key("chain_id").Uint(event.chain_id);
    item.Key("flags").Uint(event.flags);
    item.Key("detail").String(EventDetail(code, event));
}

void WriteEvent(json::JsonBuilder& item, const EventRecord& event) {
    item.BeginObject();
    WriteEventFields(item, event);
    item.EndObject();
}

void WriteWindow(json::JsonBuilder& window, const std::vector<EventRecord>& events,
                 std::uint64_t seq_start, std::uint64_t seq_end) {
    window.BeginObject();
    window.Key("event_count").Uint(events.size());
    // v6：seq 是 per-thread 序号，跨线程不可直接相减；
    // first_seq/last_seq 保留为首尾条目的本线程序号，另给出时间戳。
    window.Key("first_seq").Uint(events.empty() ? 0 : events.front().seq);
    window.Key("last_seq").Uint(events.empty() ? 0 : events.back().seq);
    window.Key("first_ts_ns").Uint(events.empty() ? 0 : events.front().ts_ns);
    window.Key("last_ts_ns").Uint(events.empty() ? 0 : events.back().ts_ns);
    // 按 thread_id 分组检测跳号（ring 覆盖/窗口截断）；
    // 首条不计，同线程的 normal/critical 两段共享同一计数器。
    std::map<std::uint32_t, std::uint64_t> last_seq_by_thread;
    std::uint64_t gaps = 0;
    for (const auto& event : events) {
        const auto found = last_seq_by_thread.find(event.thread_id);
        if (found != last_seq_by_thread.end() &&
            event.seq != found->second + 1U) {
            ++gaps;
        }
        last_seq_by_thread[event.thread_id] = event.seq;
    }
    const std::uint64_t total_published = EventRing::TotalCountAll();
    window.Key("gaps").Uint(gaps);
    window.Key("truncated")
        .Bool(gaps != 0 ||
              total_published > static_cast<std::uint64_t>(events.size()));
    window.Key("total_published").Uint(total_published);
    window.Key("capacity_per_thread").Uint(EventRing::kCapacity);
    window.Key("critical_capacity_per_thread").Uint(EventRing::kCriticalCapacity);
    window.Key("threads").Uint(EventRing::ThreadCount());
    window.Key("dropped_threads").Uint(EventRing::DroppedThreads());
    window.Key("seq_at_start").Uint(seq_start);
    window.Key("seq_at_end").Uint(seq_end);
    window.Key("changed_during_snapshot").Bool(seq_start != seq_end);
    window.EndObject();
}

void WriteTotals(json::JsonBuilder& totals) {
    struct Entry {
        const char* key;
        SchedEventCode code;
    };
    static const Entry kEntries[] = {
        {"park", SchedEventCode::kParkEnter},
        {"park_return", SchedEventCode::kParkReturn},
        {"park_rejected", SchedEventCode::kParkRejected},
        {"wake", SchedEventCode::kWakeEnqueued},
        {"wake_pending", SchedEventCode::kWakePending},
        {"wake_rejected", SchedEventCode::kWakeRejected},
        {"enqueue", SchedEventCode::kEnqueue},
        {"enqueue_rejected", SchedEventCode::kEnqueueRejected},
        {"claim_ok", SchedEventCode::kRunQueueClaimOk},
        {"claim_fail", SchedEventCode::kRunQueueClaimFail},
        {"runqueue_push", SchedEventCode::kRunQueuePush},
        {"runqueue_pop", SchedEventCode::kRunQueuePop},
        {"steal_ok", SchedEventCode::kStealOk},
        {"mutex_lock", SchedEventCode::kMutexLock},
        {"mutex_unlock", SchedEventCode::kMutexUnlock},
        {"mutex_fast_lock", SchedEventCode::kMutexFastLock},
        {"channel_send_block", SchedEventCode::kChannelSend},
        {"channel_recv_block", SchedEventCode::kChannelRecv},
        {"channel_send_ok", SchedEventCode::kChannelSendOk},
        {"channel_recv_ok", SchedEventCode::kChannelRecvOk},
        {"channel_select", SchedEventCode::kChannelSelect},
        {"pc_wait", SchedEventCode::kPCWait},
        {"pc_notify", SchedEventCode::kPCNotify},
        {"timer_arm", SchedEventCode::kTimerArm},
        {"timer_fire", SchedEventCode::kTimerFire},
        {"timer_cancel", SchedEventCode::kTimerCancel},
        {"timer_reschedule", SchedEventCode::kTimerReschedule},
        {"timer_callback", SchedEventCode::kTimerCallback},
        {"timer_enqueue", SchedEventCode::kTimerEnqueue},
        {"g_created", SchedEventCode::kGCreated},
        {"g_started", SchedEventCode::kGStarted},
        {"g_resumed", SchedEventCode::kGResumed},
        {"g_completed", SchedEventCode::kGCompleted},
        {"g_failed", SchedEventCode::kGFailed},
        {"g_cancelled", SchedEventCode::kGCancelled},
        {"worker_park", SchedEventCode::kWorkerPark},
        {"worker_unpark", SchedEventCode::kWorkerUnpark},
        {"sysmon_pass", SchedEventCode::kSysmonPass},
    };
    totals.BeginObject();
    for (const auto& entry : kEntries) {
        totals.Key(entry.key).Uint(EventRing::TotalCount(entry.code));
    }
    totals.EndObject();
}

/// parking / wake 配对结果。
struct ParkPair {
    std::uint64_t gid{0};
    std::uint64_t park_seq{0};
    std::uint64_t park_ts{0};
    std::uint64_t suspend_reason{0};
    std::uint64_t primitive_reason{0};
    std::uint64_t wake_seq{0};
    std::uint64_t wake_ts{0};
    std::uint64_t wake_code{0};
    std::uint64_t wake_reason{0};
    std::uint64_t return_seq{0};
    std::uint64_t return_ts{0};
    bool returned{false};
};

std::vector<ParkPair> PairParks(const std::vector<EventRecord>& events) {
    std::vector<ParkPair> pairs;
    std::map<std::uint64_t, std::vector<std::size_t>> open_by_gid;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (code == SchedEventCode::kParkEnter && event.gid != 0) {
            ParkPair pair;
            pair.gid = event.gid;
            pair.park_seq = event.seq;
            pair.park_ts = event.ts_ns;
            pair.suspend_reason = event.arg2;
            pair.primitive_reason = event.arg3;
            pairs.push_back(pair);
            open_by_gid[event.gid].push_back(pairs.size() - 1);
        } else if (IsWakeEventCode(code) && event.gid != 0) {
            const auto found = open_by_gid.find(event.gid);
            if (found == open_by_gid.end()) {
                continue;
            }
            for (const auto index : found->second) {
                if (pairs[index].wake_seq == 0) {
                    pairs[index].wake_seq = event.seq;
                    pairs[index].wake_ts = event.ts_ns;
                    pairs[index].wake_code = event.code;
                    pairs[index].wake_reason = event.arg3;
                    break;
                }
            }
        } else if (code == SchedEventCode::kParkReturn && event.gid != 0) {
            const auto found = open_by_gid.find(event.gid);
            if (found == open_by_gid.end()) {
                continue;
            }
            for (auto it = found->second.rbegin(); it != found->second.rend();
                 ++it) {
                if (!pairs[*it].returned) {
                    pairs[*it].returned = true;
                    pairs[*it].return_seq = event.seq;
                    pairs[*it].return_ts = event.ts_ns;
                    break;
                }
            }
        }
    }
    return pairs;
}

std::string PairStatus(const ParkPair& pair) {
    const bool woke = pair.wake_seq != 0;
    if (woke && pair.returned) {
        return "paired";
    }
    if (woke && !pair.returned) {
        return "woken_pending_resume";
    }
    if (!woke && pair.returned) {
        return "returned_without_wake";
    }
    return "open";
}

void WritePair(json::JsonBuilder& item, const ParkPair& pair) {
    item.BeginObject();
    item.Key("gid").Uint(pair.gid);
    item.Key("park_seq").Uint(pair.park_seq);
    item.Key("park_ts_ns").Uint(pair.park_ts);
    item.Key("suspend_reason")
        .String(SuspendReasonNameStable(static_cast<SuspendReason>(pair.suspend_reason)));
    item.Key("reason").String(PrimitiveReasonName(
        static_cast<PrimitiveReasonCode>(pair.primitive_reason)));
    item.Key("status").String(PairStatus(pair));
    if (pair.wake_seq != 0) {
        item.Key("wake_seq").Uint(pair.wake_seq);
        item.Key("wake_ts_ns").Uint(pair.wake_ts);
        item.Key("wake_code").String(SchedEventCodeName(
            static_cast<SchedEventCode>(pair.wake_code)));
        item.Key("wake_reason").String(PrimitiveReasonName(
            static_cast<PrimitiveReasonCode>(pair.wake_reason)));
        item.Key("wake_latency_ns")
            .Uint(pair.wake_ts > pair.park_ts ? pair.wake_ts - pair.park_ts : 0);
    } else {
        item.Key("wake_seq").Uint(0);
        item.Key("wake_ts_ns").Uint(0);
        item.Key("wake_code").String("");
        item.Key("wake_reason").String("");
        item.Key("wake_latency_ns").Uint(0);
    }
    if (pair.returned) {
        item.Key("return_seq").Uint(pair.return_seq);
        item.Key("resume_delay_ns")
            .Uint(pair.return_ts > pair.park_ts ? pair.return_ts - pair.park_ts : 0);
    } else {
        item.Key("return_seq").Uint(0);
        item.Key("resume_delay_ns").Uint(0);
    }
    item.EndObject();
}

std::string TaskStateFromScheduler(const json::Value& scheduler,
                                   std::uint64_t gid) {
    const json::Value tasks = scheduler.Find("tasks");
    if (!scheduler.IsObject() || !tasks.IsArray()) {
        return "";
    }
    for (std::size_t i = 0; i < tasks.Size(); ++i) {
        const json::Value task = tasks.At(i);
        std::uint64_t id = 0;
        task.Find("id").As(id);
        if (id == gid) {
            std::string state;
            task.Find("state").As(state);
            return state;
        }
    }
    return "";
}

bool SchedulerTaskStarted(const json::Value& scheduler, std::uint64_t gid) {
    const json::Value tasks = scheduler.Find("tasks");
    if (!scheduler.IsObject() || !tasks.IsArray()) {
        return false;
    }
    for (std::size_t i = 0; i < tasks.Size(); ++i) {
        const json::Value task = tasks.At(i);
        std::uint64_t id = 0;
        task.Find("id").As(id);
        if (id == gid) {
            bool started = false;
            task.Find("started").As(started);
            return started;
        }
    }
    return false;
}

void WriteSchedulerSummary(json::JsonBuilder& summary, const json::Value& scheduler) {
    summary.BeginObject();
    if (!scheduler.IsObject() || scheduler.Size() == 0) {
        summary.Key("available").Bool(false);
        summary.EndObject();
        return;
    }
    summary.Key("available").Bool(true);
    bool running = false;
    scheduler.Find("running").As(running);
    summary.Key("running").Bool(running);
    std::uint64_t processor_count = 0;
    scheduler.Find("processor_count").As(processor_count);
    summary.Key("processor_count").Uint(processor_count);
    std::uint64_t worker_count = 0;
    scheduler.Find("worker_count").As(worker_count);
    summary.Key("worker_count").Uint(worker_count);
    std::uint64_t runnable_total = 0;
    scheduler.Find("runnable_total").As(runnable_total);
    summary.Key("runnable_total").Uint(runnable_total);
    std::uint64_t runnable_global = 0;
    scheduler.Find("runnable_global").As(runnable_global);
    summary.Key("runnable_global").Uint(runnable_global);
    summary.Key("runqueue");
    const json::Value runqueue = scheduler.Find("runqueue");
    if (runqueue.IsObject()) {
        std::string text;
        if (json::Write(runqueue, &text)) {
            summary.RawJson(text);
        } else {
            summary.BeginObject().EndObject();
        }
    } else {
        summary.BeginObject().EndObject();
    }
    std::uint64_t sysmon_passes = 0;
    scheduler.Find("sysmon_passes").As(sysmon_passes);
    summary.Key("sysmon_passes").Uint(sysmon_passes);
    const json::Value metrics = scheduler.Find("metrics");
    if (!metrics.IsNull()) {
        std::string text;
        if (json::Write(metrics, &text)) {
            summary.Key("metrics").RawJson(text);
        }
    }
    summary.EndObject();
}

void WriteGmp(json::JsonBuilder& gmp, const json::Value& scheduler,
              const std::vector<ParkPair>& pairs) {
    gmp.BeginObject();
    gmp.Key("summary");
    WriteSchedulerSummary(gmp, scheduler);

    gmp.Key("processors").BeginArray();
    const json::Value processors = scheduler.Find("processors");
    if (processors.IsArray()) {
        for (std::size_t i = 0; i < processors.Size(); ++i) {
            const json::Value processor = processors.At(i);
            std::uint64_t id = 0;
            processor.Find("id").As(id);
            std::string state;
            processor.Find("state").As(state);
            std::uint64_t queued = 0;
            processor.Find("queued").As(queued);
            gmp.BeginObject();
            gmp.Key("id").Uint(id);
            gmp.Key("state").String(state);
            gmp.Key("queued").Uint(queued);
            gmp.EndObject();
        }
    }
    gmp.EndArray();

    gmp.Key("machines").BeginArray();
    const json::Value machines = scheduler.Find("machines");
    if (machines.IsArray()) {
        for (std::size_t i = 0; i < machines.Size(); ++i) {
            const json::Value machine = machines.At(i);
            std::uint64_t id = 0;
            machine.Find("id").As(id);
            std::string state;
            machine.Find("state").As(state);
            std::uint64_t processor_id = 0;
            machine.Find("processor").As(processor_id);
            std::uint64_t blocking_task = 0;
            machine.Find("blocking_task").As(blocking_task);
            std::uint64_t long_syscall_count = 0;
            machine.Find("long_syscall_count").As(long_syscall_count);
            bool replacement = false;
            machine.Find("replacement").As(replacement);
            gmp.BeginObject();
            gmp.Key("id").Uint(id);
            gmp.Key("state").String(state);
            gmp.Key("processor").Uint(processor_id);
            gmp.Key("blocking_task").Uint(blocking_task);
            gmp.Key("long_syscall_count").Uint(long_syscall_count);
            gmp.Key("replacement").Bool(replacement);
            gmp.EndObject();
        }
    }
    gmp.EndArray();

    gmp.Key("g").BeginArray();
    std::map<std::string, std::uint64_t> by_state;
    const json::Value tasks = scheduler.Find("tasks");
    if (tasks.IsArray()) {
        for (std::size_t i = 0; i < tasks.Size(); ++i) {
            const json::Value task = tasks.At(i);
            std::uint64_t id = 0;
            task.Find("id").As(id);
            std::string state;
            task.Find("state").As(state);
            bool started = false;
            task.Find("started").As(started);
            std::uint64_t last_processor_id = 0;
            task.Find("last_processor_id").As(last_processor_id);
            bool failed = false;
            task.Find("failed").As(failed);
            bool cancellation_requested = false;
            task.Find("cancellation_requested").As(cancellation_requested);
            gmp.BeginObject();
            gmp.Key("gid").Uint(id);
            gmp.Key("state").String(state);
            gmp.Key("started").Bool(started);
            gmp.Key("last_processor_id").Uint(last_processor_id);
            gmp.Key("failed").Bool(failed);
            gmp.Key("cancellation_requested").Bool(cancellation_requested);
            gmp.EndObject();
            ++by_state[state];
        }
    }
    gmp.EndArray();
    gmp.Key("g_by_state").BeginObject();
    for (const auto& entry : by_state) {
        gmp.Key(entry.first).Uint(entry.second);
    }
    gmp.EndObject();

    // 阻塞图：窗口内未配对的 park + 当前仍处于 kWaiting 的 G。
    // 每个条目先由 JsonBuilder 序列化成片段（对象仍动态拼，但不建 DOM 树）。
    std::map<std::uint64_t, std::string> blocked;
    std::map<std::string, std::uint64_t> blocked_by_reason;
    for (const auto& pair : pairs) {
        const std::string status = PairStatus(pair);
        if (status == "open" || status == "woken_pending_resume") {
            json::JsonBuilder item;
            WritePair(item, pair);
            blocked[pair.gid] = item.Take();
            ++blocked_by_reason[PrimitiveReasonName(
                static_cast<PrimitiveReasonCode>(pair.primitive_reason))];
        }
    }
    if (tasks.IsArray()) {
        for (std::size_t i = 0; i < tasks.Size(); ++i) {
            const json::Value task = tasks.At(i);
            std::string state;
            task.Find("state").As(state);
            std::uint64_t gid = 0;
            task.Find("id").As(gid);
            if (state == "kWaiting" && blocked.find(gid) == blocked.end()) {
                json::JsonBuilder item;
                item.BeginObject();
                item.Key("gid").Uint(gid);
                item.Key("park_seq").Uint(0);
                item.Key("park_ts_ns").Uint(0);
                item.Key("suspend_reason").String("kUnknown");
                item.Key("reason").String("kWindowMissing");
                item.Key("status").String("waiting_no_park_in_window");
                item.Key("wake_seq").Uint(0);
                item.Key("wake_ts_ns").Uint(0);
                item.Key("wake_code").String("");
                item.Key("wake_reason").String("");
                item.Key("wake_latency_ns").Uint(0);
                item.Key("return_seq").Uint(0);
                item.Key("resume_delay_ns").Uint(0);
                item.EndObject();
                blocked[gid] = item.Take();
                ++blocked_by_reason["kWindowMissing"];
            }
        }
    }
    gmp.Key("blocked").BeginObject();
    gmp.Key("count").Uint(blocked.size());
    gmp.Key("by_reason").BeginObject();
    for (const auto& entry : blocked_by_reason) {
        gmp.Key(entry.first).Uint(entry.second);
    }
    gmp.EndObject();
    gmp.Key("items").BeginArray();
    for (const auto& entry : blocked) {
        gmp.RawJson(entry.second);
    }
    gmp.EndArray();
    gmp.EndObject();
    gmp.EndObject();
}

// GCC 13 在 -O3 下会针对 std::variant 递归存储的移动构造报
// -Wmaybe-uninitialized 误报（位置落在 basic_string/stl_tree 的系统头里）。
// 这里只对这一个函数做抑制，避免把项目级的 -Wno-... 打开。
#if GO2CPP_CC_GCC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
void WriteTimerService(json::JsonBuilder& summary,
                       const json::Value& timer_service) {
    summary.BeginObject();
    if (timer_service.IsObject() && timer_service.Size() > 0) {
        summary.Key("available").Bool(true);
        const auto number = [&timer_service, &summary](const char* key) {
            std::uint64_t value = 0;
            timer_service.Find(key).As(value);
            summary.Key(key).Uint(value);
        };
        number("active");
        number("next_deadline_in_ns");
        number("armed_total");
        const json::Value stats = timer_service.Find("stats");
        const auto stat = [&stats, &summary](const char* key) {
            std::uint64_t value = 0;
            stats.Find(key).As(value);
            summary.Key(key).Uint(value);
        };
        stat("fired");
        stat("cancelled");
        stat("rescheduled");
        bool running = false;
        timer_service.Find("running").As(running);
        summary.Key("running").Bool(running);
        const json::Value sources = timer_service.Find("sources");
        if (!sources.IsNull()) {
            std::string text;
            if (json::Write(sources, &text)) {
                summary.Key("sources").RawJson(text);
            }
        }
    } else {
        summary.Key("available").Bool(false);
    }
    summary.EndObject();
}

void WriteTimerBody(json::JsonBuilder& view, const std::vector<EventRecord>& events) {
    struct TimerState {
        std::uint64_t timer_id{0};
        std::uint64_t arm_seq{0};
        std::uint64_t fire_count{0};
        std::uint64_t cancel_seq{0};
        std::uint64_t reschedule_count{0};
        std::uint64_t callback_count{0};
        std::uint64_t g_enqueue_count{0};
        std::uint64_t last_fire_ts{0};
        std::uint64_t last_callback_ts{0};
        std::uint64_t source_gid{0};
        std::uint64_t kind{0};
        std::uint64_t last_deadline_ns{0};
        bool saw_fire{false};
        bool saw_callback{false};
        bool saw_enqueue{false};
        std::vector<std::uint64_t> gids;
    };
    std::map<std::uint64_t, TimerState> timers;
    std::vector<std::string> timeline;
    std::uint64_t fire_with_callback = 0;
    std::uint64_t fire_total = 0;
    std::uint64_t fire_with_enqueue = 0;
    // 回调投递与 G 入队按时间邻近关联：执行器提交回调后立刻 spawn，
    // 两条事件在按时间排序的窗口里只隔少量条目。v6 的 seq 已是
    // per-thread，不能跨线程相减；改用排序后的条目距离。
    std::uint64_t last_callback_gid = 0;
    std::uint64_t callbacks_without_timer_id = 0;
    // fire → callback → G 入队的近邻关联（同一 timer 线程相邻记录）。
    std::size_t last_fire_index = 0;
    std::size_t last_callback_index = 0;
    bool has_last_fire = false;
    bool has_last_callback = false;
    std::size_t event_index = 0;
    std::uint64_t fire_events = 0;
    std::uint64_t fire_events_with_callback = 0;
    std::uint64_t fire_events_with_enqueue = 0;
    std::uint64_t g_enqueue_without_timer_id = 0;
    for (const auto& event : events) {
        const std::size_t current_index = event_index++;
        const auto code = static_cast<SchedEventCode>(event.code);
        if (!IsTimerEventCode(code) &&
            code != SchedEventCode::kTimerCallback &&
            code != SchedEventCode::kTimerEnqueue) {
            continue;
        }
        json::JsonBuilder item;
        item.BeginObject();
        WriteEventFields(item, event);
        item.Key("timer_id").Uint(IsTimerEventCode(code) ? event.gid : event.arg2);
        item.Key("kind").Uint(IsTimerEventCode(code) ? event.arg3 : 0);
        item.Key("deadline_ns").Uint(IsTimerEventCode(code) ? event.arg2 : 0);
        item.Key("source_gid").Uint(IsTimerEventCode(code) ? event.arg4 : event.gid);
        if (code == SchedEventCode::kTimerArm ||
            code == SchedEventCode::kTimerFire ||
            code == SchedEventCode::kTimerCancel ||
            code == SchedEventCode::kTimerReschedule) {
            TimerState& state = timers[event.gid];
            state.timer_id = event.gid;
            state.source_gid = event.arg4;
            state.kind = event.arg3;
            state.last_deadline_ns = event.arg2;
            if (code == SchedEventCode::kTimerArm) {
                state.arm_seq = event.seq;
            } else if (code == SchedEventCode::kTimerFire) {
                ++state.fire_count;
                state.last_fire_ts = event.ts_ns;
                state.saw_fire = true;
                ++fire_events;
                last_fire_index = current_index;
                has_last_fire = true;
            } else if (code == SchedEventCode::kTimerCancel) {
                state.cancel_seq = event.seq;
            } else {
                ++state.reschedule_count;
            }
        } else if (code == SchedEventCode::kTimerCallback) {
            if (event.arg2 == 0) {
                // 执行器路径的周期回调没有可用的 timer_id（ScheduleEveryOn
                // 的 repeat_callback 只能拿到回调本身）；单独计数，不能
                // 伪造成 timer_id=0 的定时器。
                ++callbacks_without_timer_id;
                item.Key("timer_id_known").Bool(false);
            } else {
                TimerState& state = timers[event.arg2];
                state.timer_id = event.arg2;
                ++state.callback_count;
                state.last_callback_ts = event.ts_ns;
                state.saw_callback = true;
                item.Key("timer_id_known").Bool(true);
            }
            if (has_last_fire && current_index - last_fire_index <= 128) {
                ++fire_events_with_callback;
            }
            last_callback_index = current_index;
            has_last_callback = true;
            last_callback_gid = event.gid;
            item.Key("source_gid").Uint(event.gid);
        } else {
            if (event.arg2 == 0) {
                // 执行器把回调交给 Scheduler 时只能拿到新 G，拿不到 timer_id；
                // 单独计数，不能伪造一个 timer_id=0 的定时器。
                ++g_enqueue_without_timer_id;
                item.Key("timer_id_known").Bool(false);
            } else {
                TimerState& state = timers[event.arg2];
                state.timer_id = event.arg2;
                ++state.g_enqueue_count;
                state.gids.push_back(event.gid);
                state.saw_enqueue = true;
                item.Key("timer_id_known").Bool(true);
            }
            item.Key("source_gid").Uint(last_callback_gid);
            if (has_last_callback && current_index - last_callback_index <= 128) {
                ++fire_events_with_enqueue;
            }
        }
        item.EndObject();
        timeline.push_back(item.Take());
    }

    fire_total = 0;
    fire_with_callback = 0;
    fire_with_enqueue = 0;
    for (const auto& entry : timers) {
        const auto& state = entry.second;
        if (state.saw_fire) {
            ++fire_total;
            if (state.saw_callback) {
                ++fire_with_callback;
            }
            if (state.saw_enqueue) {
                ++fire_with_enqueue;
            }
        }
    }
    view.Key("timers").BeginObject();
    for (const auto& entry : timers) {
        const auto& state = entry.second;
        view.Key(std::to_string(entry.first)).BeginObject();
        view.Key("timer_id").Uint(state.timer_id);
        view.Key("arm_seq").Uint(state.arm_seq);
        view.Key("fire_count").Uint(state.fire_count);
        view.Key("cancel_seq").Uint(state.cancel_seq);
        view.Key("reschedule_count").Uint(state.reschedule_count);
        view.Key("callback_count").Uint(state.callback_count);
        view.Key("g_enqueue_count").Uint(state.g_enqueue_count);
        view.Key("source_gid").Uint(state.source_gid);
        view.Key("kind").Uint(state.kind);
        view.Key("last_deadline_ns").Uint(state.last_deadline_ns);
        view.Key("g_enqueued").BeginArray();
        for (const auto gid : state.gids) {
            view.Uint(gid);
        }
        view.EndArray();
        view.EndObject();
    }
    view.EndObject();
    view.Key("timeline").BeginArray();
    for (const std::string& fragment : timeline) {
        view.RawJson(fragment);
    }
    view.EndArray();
    const std::uint64_t fire_total_all = EventRing::TotalCount(SchedEventCode::kTimerFire);
    const std::uint64_t callback_total_all =
        EventRing::TotalCount(SchedEventCode::kTimerCallback);
    view.Key("pairing").BeginObject();
    view.Key("fire_total").Uint(fire_total);
    view.Key("fire_with_callback").Uint(fire_with_callback);
    view.Key("fire_with_g_enqueue").Uint(fire_with_enqueue);
    view.Key("fire_total_all").Uint(fire_total_all);
    view.Key("callback_total_all").Uint(callback_total_all);
    view.Key("callback_without_fire_total")
        .Uint(callback_total_all > fire_total_all ? callback_total_all - fire_total_all : 0);
    view.Key("g_enqueue_total_all").Uint(EventRing::TotalCount(SchedEventCode::kTimerEnqueue));
    view.Key("callbacks_without_timer_id").Uint(callbacks_without_timer_id);
    view.Key("fire_events").Uint(fire_events);
    view.Key("fire_events_with_callback").Uint(fire_events_with_callback);
    view.Key("fire_events_with_enqueue").Uint(fire_events_with_enqueue);
    view.Key("g_enqueues_without_timer_id").Uint(g_enqueue_without_timer_id);
    view.EndObject();
}

void WriteTimer(json::JsonBuilder& view, const json::Value& timer_service,
                const std::vector<EventRecord>& events) {
    view.BeginObject();
    view.Key("service");
    WriteTimerService(view, timer_service);
    WriteTimerBody(view, events);
    view.EndObject();
}
#if GO2CPP_CC_GCC
#pragma GCC diagnostic pop
#endif

void WritePark(json::JsonBuilder& view, const std::vector<ParkPair>& pairs,
               const json::Value& scheduler) {
    std::map<std::string, std::uint64_t> by_reason;
    std::vector<std::string> items;
    std::uint64_t paired = 0;
    std::uint64_t woken_not_resumed = 0;
    std::uint64_t returned_without_wake = 0;
    std::uint64_t open = 0;
    for (const auto& pair : pairs) {
        json::JsonBuilder item;
        WritePair(item, pair);
        items.push_back(item.Take());
        const std::string reason = PrimitiveReasonName(
            static_cast<PrimitiveReasonCode>(pair.primitive_reason));
        ++by_reason[reason];
        const std::string status = PairStatus(pair);
        if (status == "paired") {
            ++paired;
        } else if (status == "woken_pending_resume") {
            ++woken_not_resumed;
        } else if (status == "returned_without_wake") {
            ++returned_without_wake;
        } else {
            ++open;
        }
    }
    const std::uint64_t park_total = EventRing::TotalCount(SchedEventCode::kParkEnter);
    const std::uint64_t wake_total = EventRing::TotalCount(SchedEventCode::kWakeEnqueued);
    view.BeginObject();
    view.Key("pairing").BeginObject();
    view.Key("checked").Uint(pairs.size());
    view.Key("paired").Uint(paired);
    view.Key("woken_pending_resume").Uint(woken_not_resumed);
    view.Key("returned_without_wake").Uint(returned_without_wake);
    view.Key("open").Uint(open);
    view.Key("park_total").Uint(park_total);
    view.Key("wake_total").Uint(wake_total);
    view.Key("park_minus_wake_total").Uint(park_total >= wake_total ? park_total - wake_total : 0);
    view.EndObject();
    view.Key("by_reason").BeginObject();
    for (const auto& entry : by_reason) {
        view.Key(entry.first).Uint(entry.second);
    }
    view.EndObject();
    view.Key("items").BeginArray();
    for (const std::string& fragment : items) {
        view.RawJson(fragment);
    }
    view.EndArray();

    // 明确 stuck：窗口内 open 的 park 且当前 G 仍处于 kWaiting。
    view.Key("stuck").BeginArray();
    for (const auto& pair : pairs) {
        if (PairStatus(pair) != "open") {
            continue;
        }
        if (TaskStateFromScheduler(scheduler, pair.gid) == "kWaiting") {
            WritePair(view, pair);
        }
    }
    view.EndArray();
    view.EndObject();
}

void WriteTimeline(json::JsonBuilder& view, std::uint64_t gid,
                   const std::vector<EventRecord>& events,
                   const json::Value& scheduler) {
    struct Marker {
        std::uint64_t seq{0};
        std::uint64_t ts_ns{0};
        std::string code;
    };
    std::vector<std::string> timeline;
    std::map<std::string, Marker> lifecycle;
    std::uint64_t park = 0;
    std::uint64_t wake = 0;
    std::uint64_t resume = 0;
    std::uint64_t push = 0;
    std::uint64_t pop = 0;
    std::uint64_t claim_ok = 0;
    std::uint64_t claim_fail = 0;
    for (const auto& event : events) {
        if (event.gid != gid) {
            continue;
        }
        const auto code = static_cast<SchedEventCode>(event.code);
        json::JsonBuilder item;
        WriteEvent(item, event);
        timeline.push_back(item.Take());
        if (code == SchedEventCode::kParkEnter) {
            ++park;
        } else if (code == SchedEventCode::kWakeEnqueued) {
            ++wake;
        } else if (code == SchedEventCode::kGResumed) {
            ++resume;
        } else if (code == SchedEventCode::kRunQueuePush) {
            ++push;
        } else if (code == SchedEventCode::kRunQueuePop) {
            ++pop;
        } else if (code == SchedEventCode::kRunQueueClaimOk) {
            ++claim_ok;
        } else if (code == SchedEventCode::kRunQueueClaimFail) {
            ++claim_fail;
        } else if (code == SchedEventCode::kGCreated ||
                   code == SchedEventCode::kGStarted ||
                   code == SchedEventCode::kGCompleted ||
                   code == SchedEventCode::kGFailed ||
                   code == SchedEventCode::kGCancelled) {
            Marker marker;
            marker.seq = event.seq;
            marker.ts_ns = event.ts_ns;
            marker.code = SchedEventCodeName(code);
            switch (code) {
                case SchedEventCode::kGCreated: lifecycle["created"] = marker; break;
                case SchedEventCode::kGStarted: lifecycle["started"] = marker; break;
                case SchedEventCode::kGCompleted: lifecycle["completed"] = marker; break;
                case SchedEventCode::kGFailed: lifecycle["failed"] = marker; break;
                default: lifecycle["cancelled"] = marker; break;
            }
        }
    }
    std::string current_state = TaskStateFromScheduler(scheduler, gid);
    if (current_state.empty() && lifecycle.count("completed") != 0) {
        current_state = "kDead";
    } else if (current_state.empty() && lifecycle.count("failed") != 0) {
        current_state = "kFailed";
    } else if (current_state.empty() && lifecycle.count("cancelled") != 0) {
        current_state = "kCancelled";
    }
    view.BeginObject();
    view.Key("gid").Uint(gid);
    view.Key("found_in_window").Bool(!timeline.empty());
    view.Key("current_state").String(current_state);
    view.Key("started").Bool(SchedulerTaskStarted(scheduler, gid));
    view.Key("lifecycle").BeginObject();
    for (const auto& entry : lifecycle) {
        view.Key(entry.first).BeginObject();
        view.Key("seq").Uint(entry.second.seq);
        view.Key("ts_ns").Uint(entry.second.ts_ns);
        view.Key("code").String(entry.second.code);
        view.EndObject();
    }
    view.EndObject();
    view.Key("counts").BeginObject();
    view.Key("events").Uint(timeline.size());
    view.Key("park").Uint(park);
    view.Key("wake").Uint(wake);
    view.Key("resume").Uint(resume);
    view.Key("runqueue_push").Uint(push);
    view.Key("runqueue_pop").Uint(pop);
    view.Key("claim_ok").Uint(claim_ok);
    view.Key("claim_fail").Uint(claim_fail);
    view.EndObject();
    view.Key("events").BeginArray();
    for (const std::string& fragment : timeline) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.EndObject();
}

void WriteSched(json::JsonBuilder& view, const std::vector<EventRecord>& events,
                const std::vector<ParkPair>& pairs,
                const json::Value& scheduler) {
    std::vector<std::string> flow;
    std::vector<std::string> chains;
    std::uint64_t enqueue = 0;
    std::uint64_t enqueue_rejected = 0;
    std::uint64_t push = 0;
    std::uint64_t pop = 0;
    std::uint64_t claim_ok = 0;
    std::uint64_t claim_fail = 0;
    std::uint64_t steal_ok = 0;
    std::uint64_t worker_park = 0;
    std::uint64_t worker_unpark = 0;
    std::uint64_t sysmon = 0;

    struct Chain {
        std::uint64_t gid{0};
        std::uint64_t last_ts_ns{0};
        std::uint64_t enqueue_seq{0};
        std::uint64_t push_seq{0};
        std::uint64_t pop_seq{0};
        std::uint64_t claim_seq{0};
        std::uint64_t resume_seq{0};
        std::uint64_t park_seq{0};
        std::uint64_t wake_seq{0};
        std::uint64_t enqueue_count{0};
        std::uint64_t claim_count{0};
        std::uint64_t park_count{0};
        std::uint64_t wake_count{0};
    };
    std::map<std::uint64_t, Chain> chain_map;
    std::uint64_t max_ts_in_window = 0;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (!IsSchedulerFlowCode(code)) {
            continue;
        }
        if (event.ts_ns > max_ts_in_window) {
            max_ts_in_window = event.ts_ns;
        }
        json::JsonBuilder item;
        WriteEvent(item, event);
        flow.push_back(item.Take());
        switch (code) {
            case SchedEventCode::kEnqueue: ++enqueue; break;
            case SchedEventCode::kEnqueueRejected: ++enqueue_rejected; break;
            case SchedEventCode::kRunQueuePush: ++push; break;
            case SchedEventCode::kRunQueuePop: ++pop; break;
            case SchedEventCode::kRunQueueClaimOk: ++claim_ok; break;
            case SchedEventCode::kRunQueueClaimFail: ++claim_fail; break;
            case SchedEventCode::kStealOk: ++steal_ok; break;
            case SchedEventCode::kWorkerPark: ++worker_park; break;
            case SchedEventCode::kWorkerUnpark: ++worker_unpark; break;
            case SchedEventCode::kSysmonPass: ++sysmon; break;
            default: break;
        }
        if (event.gid == 0) {
            continue;
        }
        Chain& chain = chain_map[event.gid];
        chain.gid = event.gid;
        // events 已按 (ts_ns, thread_id, seq) 升序，直接记最后一条的时间戳。
        chain.last_ts_ns = event.ts_ns;
        switch (code) {
            case SchedEventCode::kEnqueue:
                if (chain.enqueue_seq == 0) {
                    chain.enqueue_seq = event.seq;
                }
                ++chain.enqueue_count;
                break;
            case SchedEventCode::kRunQueuePush:
                if (chain.push_seq == 0) {
                    chain.push_seq = event.seq;
                }
                break;
            case SchedEventCode::kRunQueuePop:
                chain.pop_seq = event.seq;
                break;
            case SchedEventCode::kRunQueueClaimOk:
            case SchedEventCode::kRunQueueClaimFail:
                chain.claim_seq = event.seq;
                ++chain.claim_count;
                break;
            case SchedEventCode::kGResumed:
            case SchedEventCode::kGStarted:
                chain.resume_seq = event.seq;
                break;
            case SchedEventCode::kParkEnter:
                chain.park_seq = event.seq;
                ++chain.park_count;
                break;
            case SchedEventCode::kWakeEnqueued:
                chain.wake_seq = event.seq;
                ++chain.wake_count;
                break;
            default: break;
        }
    }

    // 只输出窗口内仍有活动、且链路不完整的 G（最多 64 条）。
    std::vector<const Chain*> candidates;
    for (const auto& entry : chain_map) {
        const Chain& chain = entry.second;
        const bool has_tail =
            chain.park_seq != 0 || chain.wake_seq != 0 ||
            chain.resume_seq != 0 || chain.claim_seq != 0;
        if (has_tail) {
            candidates.push_back(&chain);
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Chain* lhs, const Chain* rhs) {
                  return lhs->last_ts_ns > rhs->last_ts_ns;
              });
    if (candidates.size() > 64) {
        candidates.resize(64);
    }
    for (const Chain* chain : candidates) {
        json::JsonBuilder item;
        item.BeginObject();
        item.Key("gid").Uint(chain->gid);
        item.Key("enqueue_count").Uint(chain->enqueue_count);
        item.Key("claim_count").Uint(chain->claim_count);
        item.Key("park_count").Uint(chain->park_count);
        item.Key("wake_count").Uint(chain->wake_count);
        item.Key("enqueue_seq").Uint(chain->enqueue_seq);
        item.Key("push_seq").Uint(chain->push_seq);
        item.Key("pop_seq").Uint(chain->pop_seq);
        item.Key("claim_seq").Uint(chain->claim_seq);
        item.Key("resume_seq").Uint(chain->resume_seq);
        item.Key("park_seq").Uint(chain->park_seq);
        item.Key("wake_seq").Uint(chain->wake_seq);
        item.Key("state").String(TaskStateFromScheduler(scheduler, chain->gid));
        item.Key("missing").BeginArray();
        std::size_t missing_count = 0;
        if (chain->enqueue_count > chain->claim_count) {
            item.String("claim");
            ++missing_count;
        }
        if (chain->claim_count != 0 && chain->pop_seq == 0) {
            item.String("pop");
            ++missing_count;
        }
        if (chain->park_count > chain->wake_count) {
            item.String("wake");
            ++missing_count;
        }
        item.EndArray();
        item.Key("status").String(missing_count == 0 ? "complete" : "incomplete");
        item.EndObject();
        chains.push_back(item.Take());
    }

    view.BeginObject();
    view.Key("counts").BeginObject();
    view.Key("enqueue").Uint(enqueue);
    view.Key("enqueue_rejected").Uint(enqueue_rejected);
    view.Key("runqueue_push").Uint(push);
    view.Key("runqueue_pop").Uint(pop);
    view.Key("claim_ok").Uint(claim_ok);
    view.Key("claim_fail").Uint(claim_fail);
    view.Key("steal_ok").Uint(steal_ok);
    view.Key("worker_park").Uint(worker_park);
    view.Key("worker_unpark").Uint(worker_unpark);
    view.Key("sysmon_pass").Uint(sysmon);
    view.Key("max_ts_ns").Uint(max_ts_in_window);
    // 兼容旧字段名：v6 下该值已无意义，固定为 0。
    view.Key("max_seq_in_window").Uint(0);
    view.EndObject();
    view.Key("pairing").BeginObject();
    view.Key("enqueue_total").Uint(EventRing::TotalCount(SchedEventCode::kEnqueue));
    view.Key("enqueue_rejected_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kEnqueueRejected));
    view.Key("claim_ok_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kRunQueueClaimOk));
    view.Key("claim_fail_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kRunQueueClaimFail));
    view.Key("window_enqueue").Uint(enqueue);
    view.Key("window_claim_ok").Uint(claim_ok);
    view.Key("window_enqueue_pending")
        .Uint(enqueue > enqueue_rejected + claim_ok + claim_fail
                  ? enqueue - enqueue_rejected - claim_ok - claim_fail
                  : 0);
    view.Key("park_pairs").Uint(pairs.size());
    view.EndObject();
    view.Key("chains").BeginArray();
    for (const std::string& fragment : chains) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("flow").BeginArray();
    for (const std::string& fragment : flow) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.EndObject();
}

void WritePrimitives(json::JsonBuilder& view, const std::vector<EventRecord>& events,
                     const std::vector<ParkPair>& pairs) {
    std::vector<std::string> flow;
    std::vector<std::string> selects;
    std::vector<std::string> mutex_items;
    std::vector<std::string> channel_items;
    std::vector<std::string> pc_items;
    std::uint64_t mutex_lock = 0;
    std::uint64_t mutex_unlock = 0;
    std::uint64_t mutex_fast = 0;
    std::uint64_t channel_send = 0;
    std::uint64_t channel_recv = 0;
    std::uint64_t channel_send_ok = 0;
    std::uint64_t channel_recv_ok = 0;
    std::uint64_t select_count = 0;
    std::uint64_t pc_wait = 0;
    std::uint64_t pc_notify = 0;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (!IsPrimitiveCode(code)) {
            continue;
        }
        json::JsonBuilder builder;
        WriteEvent(builder, event);
        const std::string item = builder.Take();
        flow.push_back(item);
        switch (code) {
            case SchedEventCode::kMutexLock: {
                ++mutex_lock;
                mutex_items.push_back(item);
                break;
            }
            case SchedEventCode::kMutexUnlock: {
                ++mutex_unlock;
                mutex_items.push_back(item);
                break;
            }
            case SchedEventCode::kMutexFastLock:
                ++mutex_fast;
                mutex_items.push_back(item);
                break;
            case SchedEventCode::kChannelSend:
                ++channel_send;
                channel_items.push_back(item);
                break;
            case SchedEventCode::kChannelRecv:
                ++channel_recv;
                channel_items.push_back(item);
                break;
            case SchedEventCode::kChannelSendOk:
                ++channel_send_ok;
                channel_items.push_back(item);
                break;
            case SchedEventCode::kChannelRecvOk:
                ++channel_recv_ok;
                channel_items.push_back(item);
                break;
            case SchedEventCode::kChannelSelect: {
                ++select_count;
                json::JsonBuilder select_builder;
                select_builder.BeginObject();
                select_builder.Key("seq").Uint(event.seq);
                select_builder.Key("gid").Uint(event.gid);
                if (event.arg2 == kNoSelectCase) {
                    select_builder.Key("chosen").Null();
                } else {
                    select_builder.Key("chosen").Uint(event.arg2);
                }
                select_builder.Key("none").Bool(event.arg2 == kNoSelectCase);
                select_builder.EndObject();
                selects.push_back(select_builder.Take());
                break;
            }
            case SchedEventCode::kPCWait:
                ++pc_wait;
                pc_items.push_back(item);
                break;
            case SchedEventCode::kPCNotify:
            case SchedEventCode::kPCNotifyAll:
                ++pc_notify;
                pc_items.push_back(item);
                break;
            default:
                break;
        }
    }
    std::map<std::string, std::uint64_t> park_by_reason;
    for (const auto& pair : pairs) {
        const std::string reason = PrimitiveReasonName(
            static_cast<PrimitiveReasonCode>(pair.primitive_reason));
        ++park_by_reason[reason];
    }
    view.BeginObject();
    view.Key("counts").BeginObject();
    view.Key("mutex_lock").Uint(mutex_lock);
    view.Key("mutex_unlock").Uint(mutex_unlock);
    view.Key("mutex_fast_lock").Uint(mutex_fast);
    view.Key("channel_send_block").Uint(channel_send);
    view.Key("channel_recv_block").Uint(channel_recv);
    view.Key("channel_send_ok").Uint(channel_send_ok);
    view.Key("channel_recv_ok").Uint(channel_recv_ok);
    view.Key("channel_select").Uint(select_count);
    view.Key("pc_wait").Uint(pc_wait);
    view.Key("pc_notify").Uint(pc_notify);
    view.EndObject();
    view.Key("park_reason_mix").BeginObject();
    for (const auto& entry : park_by_reason) {
        view.Key(entry.first).Uint(entry.second);
    }
    view.EndObject();
    view.Key("selects").BeginArray();
    for (const std::string& fragment : selects) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("mutex").BeginArray();
    for (const std::string& fragment : mutex_items) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("channel").BeginArray();
    for (const std::string& fragment : channel_items) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("parking_condition").BeginArray();
    for (const std::string& fragment : pc_items) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("flow").BeginArray();
    for (const std::string& fragment : flow) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.EndObject();
}

void WriteCoverage(json::JsonBuilder& root, const std::vector<ParkPair>& pairs) {
    const std::uint64_t park_total = EventRing::TotalCount(SchedEventCode::kParkEnter);
    const std::uint64_t wake_total = EventRing::TotalCount(SchedEventCode::kWakeEnqueued);
    const std::uint64_t enqueue_total = EventRing::TotalCount(SchedEventCode::kEnqueue);
    const std::uint64_t enqueue_rejected_total =
        EventRing::TotalCount(SchedEventCode::kEnqueueRejected);
    const std::uint64_t claim_ok_total =
        EventRing::TotalCount(SchedEventCode::kRunQueueClaimOk);
    std::uint64_t paired = 0;
    std::uint64_t open = 0;
    for (const auto& pair : pairs) {
        if (PairStatus(pair) == "paired") {
            ++paired;
        } else if (PairStatus(pair) == "open") {
            ++open;
        }
    }
    root.Key("coverage").BeginObject();
    root.Key("park_total").Uint(park_total);
    root.Key("wake_total").Uint(wake_total);
    root.Key("park_minus_wake").Uint(park_total >= wake_total ? park_total - wake_total : 0);
    root.Key("wake_pending_total").Uint(EventRing::TotalCount(SchedEventCode::kWakePending));
    root.Key("wake_rejected_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kWakeRejected));
    root.Key("park_return_total").Uint(EventRing::TotalCount(SchedEventCode::kParkReturn));
    root.Key("park_rejected_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kParkRejected));
    root.Key("enqueue_total").Uint(enqueue_total);
    root.Key("enqueue_rejected_total").Uint(enqueue_rejected_total);
    root.Key("claim_ok_total").Uint(claim_ok_total);
    root.Key("claim_fail_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kRunQueueClaimFail));
    root.Key("enqueue_pending_total")
        .Uint(enqueue_total > enqueue_rejected_total + claim_ok_total
                  ? enqueue_total - enqueue_rejected_total - claim_ok_total
                  : 0);
    root.Key("steal_ok_total").Uint(EventRing::TotalCount(SchedEventCode::kStealOk));
    root.Key("g_created_total").Uint(EventRing::TotalCount(SchedEventCode::kGCreated));
    root.Key("g_completed_total").Uint(EventRing::TotalCount(SchedEventCode::kGCompleted));
    root.Key("g_failed_total").Uint(EventRing::TotalCount(SchedEventCode::kGFailed));
    root.Key("g_cancelled_total").Uint(EventRing::TotalCount(SchedEventCode::kGCancelled));
    root.Key("timer_fire_total").Uint(EventRing::TotalCount(SchedEventCode::kTimerFire));
    root.Key("timer_callback_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kTimerCallback));
    root.Key("timer_enqueue_total")
        .Uint(EventRing::TotalCount(SchedEventCode::kTimerEnqueue));
    root.Key("pc_wait_total").Uint(EventRing::TotalCount(SchedEventCode::kPCWait));
    root.Key("pc_notify_total").Uint(EventRing::TotalCount(SchedEventCode::kPCNotify));
    root.Key("window_pairs_checked").Uint(pairs.size());
    root.Key("window_pairs_paired").Uint(paired);
    root.Key("window_pairs_open").Uint(open);
    root.EndObject();
}

// ---------------------------------------------------------------------------
// 资源级历史视图（v3）：history / locks / channels / resources
//
// 数据来源：
//   - EventRing::Snapshot()：带 resource_id / target_gid / result / stack_id /
//     chain_id 的资源事件；
//   - 资源注册表（debug_resources.hpp）：全部 10 类并发结构的注册/注销记录；
//   - 线程栈样本表与 Fiber 链样本表：按 id 解析，视图输出时才做符号解析。
// ---------------------------------------------------------------------------

bool IsResourceEventCode(SchedEventCode code) noexcept {
    switch (code) {
        case SchedEventCode::kMutexLock:
        case SchedEventCode::kMutexUnlock:
        case SchedEventCode::kRwLockRead:
        case SchedEventCode::kRwUnlockRead:
        case SchedEventCode::kRwLockWrite:
        case SchedEventCode::kRwUnlockWrite:
        case SchedEventCode::kRecursiveLock:
        case SchedEventCode::kRecursiveUnlock:
        case SchedEventCode::kPCWait:
        case SchedEventCode::kPCNotify:
        case SchedEventCode::kPCNotifyAll:
        case SchedEventCode::kChannelSend:
        case SchedEventCode::kChannelRecv:
        case SchedEventCode::kChannelWake:
        case SchedEventCode::kChannelSendOk:
        case SchedEventCode::kChannelRecvOk:
        case SchedEventCode::kParkCaptured:
            return true;
        default:
            return false;
    }
}



bool IsLockAcquireCode(SchedEventCode code) noexcept {
    return code == SchedEventCode::kMutexLock ||
           code == SchedEventCode::kRwLockRead ||
           code == SchedEventCode::kRwLockWrite ||
           code == SchedEventCode::kRecursiveLock;
}

bool IsLockReleaseCode(SchedEventCode code) noexcept {
    return code == SchedEventCode::kMutexUnlock ||
           code == SchedEventCode::kRwUnlockRead ||
           code == SchedEventCode::kRwUnlockWrite ||
           code == SchedEventCode::kRecursiveUnlock;
}

void WriteStackSample(json::JsonBuilder& out, StackSampleId id) {
    StackSample sample;
    out.BeginObject();
    if (!LookupStackSample(id, &sample)) {
        out.Key("id").Uint(id);
        out.Key("available").Bool(false);
        out.EndObject();
        return;
    }
    out.Key("id").Uint(id);
    out.Key("available").Bool(true);
    out.Key("thread_id").Uint(sample.thread_id);
    out.Key("gid").Uint(sample.gid);
    out.Key("ts_ns").Uint(sample.ts_ns);
    out.Key("refs").Uint(sample.refs);
    out.Key("frames").BeginArray();
    for (auto& frame : ResolveStackSample(id)) {
        out.BeginObject();
        out.Key("address").Uint(static_cast<std::uint64_t>(frame.address));
        out.Key("symbol").String(frame.symbol);
        out.Key("module").String(frame.module);
        out.Key("offset").Uint(static_cast<std::uint64_t>(frame.offset));
        out.Key("resolved").Bool(frame.resolved);
        out.EndObject();
    }
    out.EndArray();
    out.EndObject();
}

void WriteFiberChain(json::JsonBuilder& out, FiberChainId id) {
    FiberChainSample sample;
    out.BeginObject();
    if (!LookupFiberChain(id, &sample)) {
        out.Key("id").Uint(id);
        out.Key("available").Bool(false);
        out.EndObject();
        return;
    }
    out.Key("id").Uint(id);
    out.Key("available").Bool(true);
    out.Key("thread_id").Uint(sample.thread_id);
    out.Key("gid").Uint(sample.gid);
    out.Key("ts_ns").Uint(sample.ts_ns);
    out.Key("refs").Uint(sample.refs);
    out.Key("nodes").BeginArray();
    for (const auto& node : sample.nodes) {
        out.BeginObject();
        out.Key("fiber_id").Uint(node.fiber_id);
        out.Key("gid").Uint(node.gid);
        out.Key("state").Uint(node.state);
        out.Key("state_name").String(FiberStateNameForDebug(node.state));
        out.Key("suspend_reason").Uint(node.suspend_reason);
        out.Key("depth").Uint(node.depth);
        out.Key("alive").Bool(node.alive);
        out.Key("main_fiber").Bool(node.main_fiber);
        out.Key("function").String(node.function);
        out.Key("stack_low").Uint(static_cast<std::uint64_t>(node.stack_low));
        out.Key("stack_high").Uint(static_cast<std::uint64_t>(node.stack_high));
        out.Key("stack_known").Bool(node.stack_known);
        out.EndObject();
    }
    out.EndArray();
    out.EndObject();
}

/// 单资源累计统计（视图中按资源 id 聚合）。
struct ResourceStats {
    std::uint64_t events{0};
    std::uint64_t holds{0};
    std::uint64_t waits{0};       ///< result=blocked 的次数
    std::uint64_t wakes{0};       ///< result=wake 的次数
    std::uint64_t timeouts{0};
    std::uint64_t cancels{0};
    std::uint64_t max_waiters{0};
    std::uint64_t hold_ns_total{0};
    std::uint64_t hold_ns_max{0};
    std::uint64_t wait_ns_total{0};
    std::uint64_t wait_ns_max{0};
    std::uint64_t sends{0};
    std::uint64_t recvs{0};
    std::uint64_t send_blocked{0};
    std::uint64_t recv_blocked{0};
    std::uint64_t value_known{0};
    std::uint64_t last_value{0};
    std::map<std::uint64_t, std::uint64_t> hold_start; ///< actor -> ts
    std::map<std::uint64_t, std::uint64_t> wait_start; ///< actor -> ts
};

void AccumulateResourceEvent(ResourceStats& stats, const EventRecord& event) {
    const auto code = static_cast<SchedEventCode>(event.code);
    const auto result = static_cast<ResourceResult>(event.result);
    ++stats.events;
    stats.max_waiters =
        std::max<std::uint64_t>(stats.max_waiters, event.waiters);
    if (result == ResourceResult::kBlocked) {
        ++stats.waits;
        stats.wait_start[event.gid] = event.ts_ns;
        if (code == SchedEventCode::kChannelSend) {
            ++stats.send_blocked;
        } else if (code == SchedEventCode::kChannelRecv) {
            ++stats.recv_blocked;
        }
    } else if (result == ResourceResult::kWake) {
        ++stats.wakes;
    } else if (result == ResourceResult::kTimeout) {
        ++stats.timeouts;
    } else if (result == ResourceResult::kCancelled) {
        ++stats.cancels;
    }
    if (code == SchedEventCode::kChannelSend ||
        code == SchedEventCode::kChannelSendOk) {
        ++stats.sends;
        if ((event.flags & kResourceFlagValueKnown) != 0U) {
            ++stats.value_known;
            stats.last_value = event.value;
        }
    } else if (code == SchedEventCode::kChannelRecv ||
               code == SchedEventCode::kChannelRecvOk) {
        ++stats.recvs;
        if ((event.flags & kResourceFlagValueKnown) != 0U) {
            ++stats.value_known;
            stats.last_value = event.value;
        }
    }
    if (IsLockAcquireCode(code)) {
        if (result == ResourceResult::kOk) {
            ++stats.holds;
            auto it = stats.hold_start.find(event.gid);
            if (it != stats.hold_start.end()) {
                // 同一 actor 重复 acquire（递归锁）：先按上一段结算。
                const std::uint64_t elapsed =
                    event.ts_ns >= it->second ? event.ts_ns - it->second : 0;
                stats.hold_ns_total += elapsed;
                stats.hold_ns_max = std::max(stats.hold_ns_max, elapsed);
            }
            stats.hold_start[event.gid] = event.ts_ns;
        }
        // 等待结束：同 actor 的 blocked -> ok / timeout / cancel。
        // 注意 blocked 事件本身就是 acquire code（kMutexLock 等），必须
        // 排除它自己，否则刚写入的起点会被同一事件立刻配对成 0。
        if (result != ResourceResult::kBlocked) {
            auto wait_it = stats.wait_start.find(event.gid);
            if (wait_it != stats.wait_start.end()) {
                if (event.ts_ns >= wait_it->second) {
                    const std::uint64_t elapsed = event.ts_ns - wait_it->second;
                    stats.wait_ns_total += elapsed;
                    stats.wait_ns_max = std::max(stats.wait_ns_max, elapsed);
                }
                stats.wait_start.erase(wait_it);
            }
        }
    }
    if (IsLockReleaseCode(code)) {
        auto it = stats.hold_start.find(event.gid);
        if (it != stats.hold_start.end()) {
            const std::uint64_t elapsed =
                event.ts_ns >= it->second ? event.ts_ns - it->second : 0;
            stats.hold_ns_total += elapsed;
            stats.hold_ns_max = std::max(stats.hold_ns_max, elapsed);
            stats.hold_start.erase(it);
        }
    }
}

void WriteResourceStats(json::JsonBuilder& out, const ResourceStats& stats) {
    out.BeginObject();
    out.Key("events").Uint(stats.events);
    out.Key("holds").Uint(stats.holds);
    out.Key("hold_ns_total").Uint(stats.hold_ns_total);
    out.Key("hold_ns_max").Uint(stats.hold_ns_max);
    out.Key("waits").Uint(stats.waits);
    out.Key("wait_ns_total").Uint(stats.wait_ns_total);
    out.Key("wait_ns_max").Uint(stats.wait_ns_max);
    out.Key("wakes").Uint(stats.wakes);
    out.Key("timeouts").Uint(stats.timeouts);
    out.Key("cancels").Uint(stats.cancels);
    out.Key("max_waiters").Uint(stats.max_waiters);
    out.Key("sends").Uint(stats.sends);
    out.Key("recvs").Uint(stats.recvs);
    out.Key("send_blocked").Uint(stats.send_blocked);
    out.Key("recv_blocked").Uint(stats.recv_blocked);
    out.Key("value_known").Uint(stats.value_known);
    out.Key("last_value").Uint(stats.last_value);
    out.EndObject();
}

void WriteResourceInfoFields(json::JsonBuilder& out, const ResourceInfo& info) {
    out.Key("id").Uint(info.id);
    out.Key("kind").String(ResourceKindName(info.kind));
    out.Key("kind_code").Uint(static_cast<std::uint32_t>(info.kind));
    out.Key("name").String(info.name);
    out.Key("address").Uint(static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(info.address)));
    out.Key("alive").Bool(info.alive);
    out.Key("created_seq").Uint(info.created_seq);
    out.Key("created_ts_ns").Uint(info.created_ts_ns);
    out.Key("destroyed_seq").Uint(info.destroyed_seq);
    out.Key("destroyed_ts_ns").Uint(info.destroyed_ts_ns);
}

void WriteResourceInfo(json::JsonBuilder& out, const ResourceInfo& info) {
    out.BeginObject();
    WriteResourceInfoFields(out, info);
    out.EndObject();
}

/// 全部资源的累计统计（按 resource_id 聚合事件）。
std::map<ResourceId, ResourceStats> AggregateResourceStats(
    const std::vector<EventRecord>& events) {
    std::map<ResourceId, ResourceStats> stats;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (!IsResourceEventCode(code) || event.resource_id == 0) {
            continue;
        }
        AccumulateResourceEvent(stats[event.resource_id], event);
    }
    return stats;
}

void WriteResourceHistory(json::JsonBuilder& view, std::uint64_t resource_id,
                          const std::vector<EventRecord>& events) {
    std::vector<std::string> timeline;
    ResourceStats stats;
    for (const auto& event : events) {
        const auto code = static_cast<SchedEventCode>(event.code);
        if (!IsResourceEventCode(code)) {
            continue;
        }
        if (resource_id == 0) {
            if (code != SchedEventCode::kParkCaptured) {
                continue;
            }
        } else if (event.resource_id != resource_id) {
            continue;
        }
        json::JsonBuilder item;
        item.BeginObject();
        WriteEventFields(item, event);
        item.Key("actor_gid").Uint(event.gid);
        item.Key("waiters").Uint(event.waiters);
        if (event.stack_id != 0) {
            item.Key("stack");
            WriteStackSample(item, event.stack_id);
        }
        if (event.chain_id != 0) {
            item.Key("fiber_chain");
            WriteFiberChain(item, event.chain_id);
        }
        item.EndObject();
        timeline.push_back(item.Take());
        AccumulateResourceEvent(stats, event);
    }

    view.BeginObject();
    ResourceInfo info;
    if (resource_id != 0 && LookupResource(resource_id, &info)) {
        view.Key("resource");
        WriteResourceInfo(view, info);
    } else if (resource_id != 0) {
        view.Key("resource").BeginObject();
        view.Key("id").Uint(resource_id);
        view.Key("known").Bool(false);
        view.EndObject();
    }
    view.Key("resource_id").Uint(resource_id);
    view.Key("events").BeginArray();
    for (const std::string& fragment : timeline) {
        view.RawJson(fragment);
    }
    view.EndArray();
    view.Key("count").Uint(timeline.size());
    view.Key("summary");
    WriteResourceStats(view, stats);
    view.Key("stack_samples").Uint(StackSampleCount());
    view.Key("fiber_chain_samples").Uint(FiberChainCount());
    view.EndObject();
}

void WriteLocks(json::JsonBuilder& view, const std::vector<EventRecord>& events) {
    const auto stats = AggregateResourceStats(events);
    std::uint64_t lock_resources = 0;
    std::uint64_t holds = 0;
    std::uint64_t waits = 0;
    std::uint64_t wakes = 0;
    view.BeginObject();
    view.Key("locks").BeginArray();
    for (const auto& info : SnapshotResources()) {
        switch (info.kind) {
            case ResourceKind::kMutex:
            case ResourceKind::kRwMutex:
            case ResourceKind::kRecursiveMutex:
            case ResourceKind::kTimedMutex:
                break;
            default:
                continue;
        }
        ++lock_resources;
        view.BeginObject();
        WriteResourceInfoFields(view, info);
        const auto it = stats.find(info.id);
        if (it != stats.end()) {
            const ResourceStats& numbers = it->second;
            view.Key("events").Uint(numbers.events);
            view.Key("holds").Uint(numbers.holds);
            view.Key("hold_ns_total").Uint(numbers.hold_ns_total);
            view.Key("hold_ns_max").Uint(numbers.hold_ns_max);
            view.Key("waits").Uint(numbers.waits);
            view.Key("wait_ns_total").Uint(numbers.wait_ns_total);
            view.Key("wait_ns_max").Uint(numbers.wait_ns_max);
            view.Key("wakes").Uint(numbers.wakes);
            view.Key("timeouts").Uint(numbers.timeouts);
            view.Key("cancels").Uint(numbers.cancels);
            view.Key("max_waiters").Uint(numbers.max_waiters);
            holds += numbers.holds;
            waits += numbers.waits;
            wakes += numbers.wakes;
        } else {
            view.Key("events").Uint(0);
            view.Key("holds").Uint(0);
            view.Key("waits").Uint(0);
            view.Key("wakes").Uint(0);
            view.Key("max_waiters").Uint(0);
        }
        view.EndObject();
    }
    view.EndArray();
    view.Key("counts").BeginObject();
    view.Key("resources").Uint(lock_resources);
    view.Key("holds").Uint(holds);
    view.Key("waits").Uint(waits);
    view.Key("wakes").Uint(wakes);
    view.EndObject();
    view.EndObject();
}

void WriteChannels(json::JsonBuilder& view, const std::vector<EventRecord>& events) {
    const auto stats = AggregateResourceStats(events);
    std::uint64_t channel_resources = 0;
    std::uint64_t sends = 0;
    std::uint64_t recvs = 0;
    std::uint64_t blocked = 0;
    std::uint64_t wakes = 0;
    view.BeginObject();
    view.Key("channels").BeginArray();
    for (const auto& info : SnapshotResources()) {
        if (info.kind != ResourceKind::kChannel) {
            continue;
        }
        ++channel_resources;
        view.BeginObject();
        WriteResourceInfoFields(view, info);
        const auto it = stats.find(info.id);
        if (it != stats.end()) {
            const ResourceStats& numbers = it->second;
            view.Key("events").Uint(numbers.events);
            view.Key("sends").Uint(numbers.sends);
            view.Key("recvs").Uint(numbers.recvs);
            view.Key("send_blocked").Uint(numbers.send_blocked);
            view.Key("recv_blocked").Uint(numbers.recv_blocked);
            view.Key("wakes").Uint(numbers.wakes);
            view.Key("max_waiters").Uint(numbers.max_waiters);
            view.Key("value_known").Uint(numbers.value_known);
            view.Key("last_value").Uint(numbers.last_value);
            sends += numbers.sends;
            recvs += numbers.recvs;
            blocked += numbers.send_blocked + numbers.recv_blocked;
            wakes += numbers.wakes;
        } else {
            view.Key("events").Uint(0);
            view.Key("sends").Uint(0);
            view.Key("recvs").Uint(0);
            view.Key("wakes").Uint(0);
            view.Key("max_waiters").Uint(0);
        }
        view.EndObject();
    }
    view.EndArray();
    view.Key("counts").BeginObject();
    view.Key("resources").Uint(channel_resources);
    view.Key("sends").Uint(sends);
    view.Key("recvs").Uint(recvs);
    view.Key("blocked").Uint(blocked);
    view.Key("wakes").Uint(wakes);
    view.EndObject();
    view.EndObject();
}

void WriteResources(json::JsonBuilder& view, const std::vector<EventRecord>& events) {
    const auto stats = AggregateResourceStats(events);
    std::map<std::string, std::uint64_t> by_kind;
    std::uint64_t alive = 0;
    std::size_t count = 0;
    view.BeginObject();
    view.Key("resources").BeginArray();
    for (const auto& info : SnapshotResources()) {
        ++count;
        view.BeginObject();
        WriteResourceInfoFields(view, info);
        const auto it = stats.find(info.id);
        view.Key("event_count").Uint(it == stats.end() ? 0 : it->second.events);
        if (it != stats.end()) {
            view.Key("holds").Uint(it->second.holds);
            view.Key("waits").Uint(it->second.waits);
            view.Key("wakes").Uint(it->second.wakes);
            view.Key("max_waiters").Uint(it->second.max_waiters);
        }
        view.EndObject();
        ++by_kind[ResourceKindName(info.kind)];
        if (info.alive) {
            ++alive;
        }
    }
    view.EndArray();
    view.Key("count").Uint(count);
    view.Key("alive").Uint(alive);
    view.Key("by_kind").BeginObject();
    for (const auto& entry : by_kind) {
        view.Key(entry.first).Uint(entry.second);
    }
    view.EndObject();
    view.Key("stack_samples").Uint(StackSampleCount());
    view.Key("stack_dropped").Uint(StackSampleDropped());
    view.Key("fiber_chain_samples").Uint(FiberChainCount());
    view.Key("fiber_chain_dropped").Uint(FiberChainDropped());

    // 项目内共有 10 类并发结构；明确列出覆盖状态，不静默跳过。
    view.Key("coverage").BeginArray();
    const auto add_kind = [&view](const char* kind, bool instrumented,
                                  const char* reason) {
        view.BeginObject();
        view.Key("kind").String(kind);
        view.Key("instrumented").Bool(instrumented);
        view.Key("reason").String(reason);
        view.EndObject();
    };
    add_kind("sync::Mutex", true, "");
    add_kind("sync::RWMutex", true, "");
    add_kind("sync::RecursiveMutex", true, "");
    add_kind("core::ParkingCondition", true, "");
    add_kind("Channel<T>", true, "");
    add_kind("sync::ConditionVariable", true, "");
    add_kind("sync::WaitGroup", true, "");
    add_kind("sync::TimedMutex", true, "");
    add_kind("sync::SpinMutex", false,
             "纯自旋锁：无等待队列、无 park/唤醒事件；插桩会给无竞争路径"
             "增加原子操作，且无法提供等待者/唤醒字段");
    add_kind("core::FutexMutex", false,
             "最底层门闩：所有原语内部都经过它；逐次插桩会产生事件风暴并"
             "污染上层原语的资源归因，故只通过上层原语观测");
    view.EndArray();
    view.EndObject();
}

}  // namespace

bool IsKnownViewName(std::string_view name) noexcept {
    return name == "gmp" || name == "timeline" || name == "sched" ||
           name == "park" || name == "timer" || name == "primitives" ||
           name == "history" || name == "locks" || name == "channels" ||
           name == "resources";
}

std::string BuildViewJson(std::string_view name, std::uint64_t gid,
                          const std::string& scheduler_json,
                          const std::string& timer_json,
                          const std::string& io_json) {
    json::JsonBuilder root;
    const auto write_error = [&root, name](const char* error) {
        root.BeginObject();
        root.Key("schema").String("go2cpp.dump.view.error/1");
        root.Key("version").Int(1);
        root.Key("ok").Bool(false);
        root.Key("error").String(error);
        root.Key("view").String(name);
        root.EndObject();
        return root.Take() + "\n";
    };
    if (!IsKnownViewName(name)) {
        return write_error("unknown-view");
    }
    if (name == "timeline" && gid == 0) {
        return write_error("missing-gid");
    }

    const std::uint64_t seq_start = EventRing::PublishedEvents();
    const std::vector<EventRecord> events = EventRing::Snapshot(0);
    const std::uint64_t seq_end = EventRing::PublishedEvents();
    json::Document scheduler_doc;
    json::Document timer_doc;
    json::Document io_doc;
    ParseViewInto(scheduler_json, scheduler_doc);
    ParseViewInto(timer_json, timer_doc);
    ParseViewInto(io_json, io_doc);
    const std::vector<ParkPair> pairs = PairParks(events);

    root.BeginObject();
    root.Key("schema").String("go2cpp.dump.view." + std::string(name) + "/1");
    root.Key("version").Int(1);
    root.Key("ok").Bool(true);
    root.Key("view").String(name);
    root.Key("gid").Uint(gid);
    root.Key("generated_seq").Uint(seq_end);
    root.Key("event_ring_enabled").Bool(EventRing::Enabled());
    root.Key("window");
    WriteWindow(root, events, seq_start, seq_end);
    root.Key("totals");
    WriteTotals(root);
    WriteCoverage(root, pairs);

    if (name == "gmp") {
        root.Key("gmp");
        WriteGmp(root, scheduler_doc.Root(), pairs);
        root.Key("resources").BeginObject();
        root.Key("timer");
        WriteTimerService(root, timer_doc.Root());
        root.Key("io");
        const json::Value io = io_doc.Root();
        if (io.IsObject() && io.Size() > 0) {
            std::string text;
            if (json::Write(io, &text)) {
                root.RawJson(text);
            } else {
                root.Null();
            }
        } else {
            root.Null();
        }
        root.EndObject();
    } else if (name == "timeline") {
        root.Key("timeline");
        WriteTimeline(root, gid, events, scheduler_doc.Root());
        root.Key("parks").BeginArray();
        for (const auto& pair : pairs) {
            if (pair.gid == gid) {
                WritePair(root, pair);
            }
        }
        root.EndArray();
    } else if (name == "sched") {
        root.Key("sched");
        WriteSched(root, events, pairs, scheduler_doc.Root());
    } else if (name == "park") {
        root.Key("park");
        WritePark(root, pairs, scheduler_doc.Root());
    } else if (name == "timer") {
        root.Key("timer");
        WriteTimer(root, timer_doc.Root(), events);
    } else if (name == "primitives") {
        root.Key("primitives");
        WritePrimitives(root, events, pairs);
    } else if (name == "history") {
        // history 复用 `VIEW <name> [n]` 的数值参数：对 history 它是
        // ResourceId，而不是 gid（服务端无需新增协议字段）。
        root.Key("history");
        WriteResourceHistory(root, gid, events);
    } else if (name == "locks") {
        root.Key("locks");
        WriteLocks(root, events);
    } else if (name == "channels") {
        root.Key("channels");
        WriteChannels(root, events);
    } else if (name == "resources") {
        root.Key("resources");
        WriteResources(root, events);
    }
    root.EndObject();
    return root.Take() + "\n";
}


bool RegisterTimer(const std::string& name, core::TimerService& service) {
    if (name.empty()) {
        return false;
    }
#if defined(_WIN32)
    // Windows：DebugServer（Unix domain socket + /proc 内省）未移植，
    // RegisterTimer 无处挂载。返回 false 表示**未注册**——调用方可据此知道
    // dump 里不会有该 timer，而不是假装成功。对应能力缺失记录见
    // important_docs/platform_diff/WindowsCantDo/。
    (void)service;
    return false;
#else
    return DebugServer::Instance().Register(
        name, "TimerService active/next-deadline/source stats/thread state",
        [&service]() { return DumpTimer(service); });
#endif
}

}  // namespace go2cpp::debug
