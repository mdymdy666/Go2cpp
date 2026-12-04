/**
 * @file scheduler_probe.cpp
 * @brief GMP 调度器探针实现。
 */
#include "scheduler_probe.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <utility>

namespace demo01 {

namespace {

/// G 列表单次最多返回多少条（全量只给计数，避免 1w Fiber 时 JSON 爆炸）。
constexpr std::size_t kMaxFiberRows = 80;
/// 最近事件在 UI 上最多展示多少条。
constexpr std::size_t kRecentEventRows = 20;

/// @brief 把 steady_clock 时间点折算成纳秒（为 0 时返回当前时间）。
std::uint64_t EventStampNs(const go2cpp::SchedulerEvent& event) {
    const auto duration = event.timestamp.time_since_epoch();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(duration);
    return ns.count() > 0 ? static_cast<std::uint64_t>(ns.count()) : NowNs();
}

}  // namespace

// ---------------------------------------------------------------------------
// DemoObserver
// ---------------------------------------------------------------------------

void DemoObserver::OnEvent(const go2cpp::SchedulerEvent& event) {
    const std::uint64_t stamp = EventStampNs(event);
    const char* type = nullptr;
    switch (event.type) {
        case go2cpp::SchedulerEventType::kTaskStarted:
            type = "started";
            started_.fetch_add(1, std::memory_order_relaxed);
            break;
        case go2cpp::SchedulerEventType::kTaskSuspended:
            type = "park";
            suspended_.fetch_add(1, std::memory_order_relaxed);
            break;
        case go2cpp::SchedulerEventType::kTaskCompleted:
            type = "completed";
            completed_.fetch_add(1, std::memory_order_relaxed);
            break;
        case go2cpp::SchedulerEventType::kTaskFailed:
            type = "failed";
            failed_.fetch_add(1, std::memory_order_relaxed);
            break;
        case go2cpp::SchedulerEventType::kTaskCancelled:
            type = "cancelled";
            cancelled_.fetch_add(1, std::memory_order_relaxed);
            break;
        default:
            // worker 生命周期事件不进时间线：它们与 G 无关，避免误导。
            return;
    }

    std::lock_guard<std::mutex> lock(ring_mutex_);
    RecentEvent& slot = ring_[ring_next_];
    slot.ts_ns = stamp;
    slot.gid = static_cast<std::uint64_t>(event.task_id);
    slot.mid = static_cast<std::uint64_t>(event.machine_id);
    slot.pid = static_cast<std::uint32_t>(event.processor_id);
    slot.type = type;
    ring_next_ = (ring_next_ + 1) % kRingSize;
    if (ring_count_ < kRingSize) {
        ++ring_count_;
    }
}

EventCounters DemoObserver::Counters() const {
    EventCounters counters;
    counters.started = started_.load(std::memory_order_relaxed);
    counters.suspended = suspended_.load(std::memory_order_relaxed);
    counters.completed = completed_.load(std::memory_order_relaxed);
    counters.failed = failed_.load(std::memory_order_relaxed);
    counters.cancelled = cancelled_.load(std::memory_order_relaxed);
    return counters;
}

std::vector<RecentEvent> DemoObserver::Recent(std::size_t limit) const {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    const std::size_t count = std::min(limit, ring_count_);
    const std::size_t first = ring_count_ < kRingSize ? 0 : ring_next_;
    std::vector<RecentEvent> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(ring_[(first + i) % kRingSize]);
    }
    return out;
}

void DemoObserver::Reset() {
    started_.store(0, std::memory_order_relaxed);
    suspended_.store(0, std::memory_order_relaxed);
    completed_.store(0, std::memory_order_relaxed);
    failed_.store(0, std::memory_order_relaxed);
    cancelled_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_count_ = 0;
    ring_next_ = 0;
}

// ---------------------------------------------------------------------------
// SchedulerProbe
// ---------------------------------------------------------------------------

SchedulerProbe::SchedulerProbe(go2cpp::Scheduler& scheduler,
                               DemoObserver& observer)
    : scheduler_(scheduler), observer_(observer) {}

SchedulerProbe::~SchedulerProbe() { Stop(); }

void SchedulerProbe::Start() {
    if (started_) {
        return;
    }
    started_ = true;
    stop_sampler_.store(false, std::memory_order_release);
    sampler_ = std::thread([this] {
        while (!stop_sampler_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(kSampleInterval);
            SampleOnce();
        }
    });
}

void SchedulerProbe::Stop() {
    if (!started_) {
        return;
    }
    stop_sampler_.store(true, std::memory_order_release);
    if (sampler_.joinable()) {
        sampler_.join();
    }
    started_ = false;
}

void SchedulerProbe::SampleOnce() {
    const std::uint64_t now = NowNs();
    const auto metrics = scheduler_.metrics();
    const std::uint64_t runnable =
        static_cast<std::uint64_t>(scheduler_.runnable_count());
    const std::uint64_t fibers =
        static_cast<std::uint64_t>(scheduler_.DebugSnapshotTasks().size());

    std::lock_guard<std::mutex> lock(sample_mutex_);
    const std::uint64_t elapsed_ns =
        last_sample_.last_ns == 0
            ? 1'000'000'000ULL
            : std::max<std::uint64_t>(now - last_sample_.last_ns, 1'000'000ULL);
    const double seconds = static_cast<double>(elapsed_ns) / 1e9;

    const std::uint64_t steal_delta =
        metrics.steal_pops >= last_sample_.steal_pops
            ? metrics.steal_pops - last_sample_.steal_pops
            : 0;
    const EventCounters counters = observer_.Counters();
    const std::uint64_t park_delta =
        counters.suspended >= last_sample_.suspended
            ? counters.suspended - last_sample_.suspended
            : 0;

    runnable_curve_.Push(static_cast<double>(runnable));
    fibers_curve_.Push(static_cast<double>(fibers));
    steal_curve_.Push(static_cast<double>(steal_delta) / seconds);
    park_curve_.Push(static_cast<double>(park_delta) / seconds);
    thread_curve_.Push(static_cast<double>(ThreadCount()));

    last_sample_.steal_pops = metrics.steal_pops;
    last_sample_.local_pops = metrics.local_queue_pops;
    last_sample_.task_runs = metrics.task_runs;
    last_sample_.suspended = counters.suspended;
    last_sample_.last_ns = now;
}

std::uint64_t SchedulerProbe::FibersAlive() const {
    return static_cast<std::uint64_t>(scheduler_.DebugSnapshotTasks().size());
}

SchedulerProbe::SysmonStats SchedulerProbe::Sysmon() const {
    SysmonStats stats;
    for (const auto& machine : scheduler_.machines()) {
        if (machine.processor_detached) {
            ++stats.detached_machines;
        }
        stats.long_syscalls += machine.long_syscall_count;
        if (machine.replacement) {
            ++stats.replacement_machines;
        }
        if (machine.state == go2cpp::scheduler::MState::kBlocking) {
            ++stats.blocking_machines;
        }
        if (machine.state == go2cpp::scheduler::MState::kParked) {
            ++stats.parked_machines;
        }
    }
    return stats;
}

SchedulerCurves SchedulerProbe::Curves() const {
    SchedulerCurves curves;
    curves.runnable = runnable_curve_.Values();
    curves.fibers_alive = fibers_curve_.Values();
    curves.steal_rate = steal_curve_.Values();
    curves.park_rate = park_curve_.Values();
    curves.thread_count = thread_curve_.Values();
    return curves;
}

void SchedulerProbe::ResetCounters() {
    observer_.Reset();
    runnable_curve_.Clear();
    fibers_curve_.Clear();
    steal_curve_.Clear();
    park_curve_.Clear();
    thread_curve_.Clear();
    std::lock_guard<std::mutex> lock(sample_mutex_);
    last_sample_ = SampleState{};
}

const char* SchedulerProbe::PStateName(go2cpp::scheduler::PState state) {
    switch (state) {
        case go2cpp::scheduler::PState::kIdle: return "Idle";
        case go2cpp::scheduler::PState::kRunning: return "Running";
        case go2cpp::scheduler::PState::kStopping: return "Stopping";
        case go2cpp::scheduler::PState::kDead: return "Dead";
    }
    return "Unknown";
}

const char* SchedulerProbe::MStateName(go2cpp::scheduler::MState state) {
    switch (state) {
        case go2cpp::scheduler::MState::kIdle: return "Idle";
        case go2cpp::scheduler::MState::kRunning: return "Running";
        case go2cpp::scheduler::MState::kBlocking: return "Blocking";
        case go2cpp::scheduler::MState::kParked: return "Parked";
        case go2cpp::scheduler::MState::kStopping: return "Stopping";
        case go2cpp::scheduler::MState::kDead: return "Dead";
    }
    return "Unknown";
}

const char* SchedulerProbe::GStateName(go2cpp::scheduler::GState state) {
    switch (state) {
        case go2cpp::scheduler::GState::kNew: return "New";
        case go2cpp::scheduler::GState::kRunnable: return "Runnable";
        case go2cpp::scheduler::GState::kRunning: return "Running";
        case go2cpp::scheduler::GState::kWaiting: return "Waiting";
        case go2cpp::scheduler::GState::kDead: return "Dead";
        case go2cpp::scheduler::GState::kCancelled: return "Cancelled";
        case go2cpp::scheduler::GState::kFailed: return "Failed";
    }
    return "Unknown";
}

std::string SchedulerProbe::ProcessorsJson() {
    const auto processors = scheduler_.processors();
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < processors.size(); ++i) {
        const auto& processor = processors[i];
        if (i != 0) {
            out << ",";
        }
        out << "{\"id\":" << processor.id
            << ",\"state\":\"" << PStateName(processor.state)
            << "\",\"queued\":" << processor.queued << "}";
    }
    out << "]";
    return out.str();
}

std::string SchedulerProbe::MachinesJson() {
    const auto machines = scheduler_.machines();
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < machines.size(); ++i) {
        const auto& machine = machines[i];
        if (i != 0) {
            out << ",";
        }
        out << "{\"id\":" << machine.id << ",\"state\":\""
            << MStateName(machine.state) << "\",\"processor\":" << machine.processor
            << ",\"detached\":" << (machine.processor_detached ? "true" : "false")
            << ",\"replacement\":" << (machine.replacement ? "true" : "false")
            << ",\"blocking_task\":" << machine.blocking_task
            << ",\"long_syscalls\":" << machine.long_syscall_count
            << ",\"affinity_hits\":" << machine.affinity_hits
            << ",\"affinity_misses\":" << machine.affinity_misses
            << ",\"runnext_hits\":" << machine.runnext_hits
            << ",\"same_machine_resumes\":" << machine.same_machine_resumes
            << ",\"cross_machine_resumes\":" << machine.cross_machine_resumes
            << "}";
    }
    out << "]";
    return out.str();
}

std::string SchedulerProbe::FibersJson() {
    auto tasks = scheduler_.DebugSnapshotTasks();
    std::sort(tasks.begin(), tasks.end(),
              [](const go2cpp::scheduler::TaskSnapshot& a,
                 const go2cpp::scheduler::TaskSnapshot& b) {
                  return a.id < b.id;
              });
    const std::size_t limit = std::min(tasks.size(), kMaxFiberRows);
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < limit; ++i) {
        const auto& task = tasks[i];
        if (i != 0) {
            out << ",";
        }
        out << "{\"g\":" << task.id << ",\"state\":\"" << GStateName(task.state)
            << "\",\"queued\":" << (task.queued ? "true" : "false")
            << ",\"started\":" << (task.started ? "true" : "false")
            << ",\"failed\":" << (task.failed ? "true" : "false")
            << ",\"task_class\":" << task.task_class
            << ",\"last_p\":" << task.last_processor_id << "}";
    }
    out << "]";
    return out.str();
}

std::string SchedulerProbe::RecentEventsJson() {
    const auto events = observer_.Recent(kRecentEventRows);
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < events.size(); ++i) {
        const RecentEvent& event = events[i];
        if (i != 0) {
            out << ",";
        }
        out << "{\"ts_ns\":" << event.ts_ns << ",\"type\":\"" << event.type
            << "\",\"g\":" << event.gid << ",\"m\":" << event.mid
            << ",\"p\":" << event.pid << "}";
    }
    out << "]";
    return out.str();
}

std::string SchedulerProbe::SchedulerJson() {
    const auto metrics = scheduler_.metrics();
    const EventCounters counters = observer_.Counters();
    const SysmonStats sysmon = Sysmon();
    const SchedulerCurves curves = Curves();
    const std::uint64_t runnable =
        static_cast<std::uint64_t>(scheduler_.runnable_count());
    const std::uint64_t global =
        static_cast<std::uint64_t>(scheduler_.global_runnable_count());
    const std::uint64_t fibers = FibersAlive();
    const std::uint64_t total_pops = metrics.local_queue_pops + metrics.steal_pops;
    const double steal_ratio =
        total_pops == 0 ? 0.0
                        : static_cast<double>(metrics.steal_pops) /
                              static_cast<double>(total_pops) * 100.0;

    std::ostringstream out;
    out << "\"processor_count\":" << scheduler_.processor_count()
        << ",\"worker_count\":" << scheduler_.worker_count()
        << ",\"is_running\":" << (scheduler_.is_running() ? "true" : "false")
        << ",\"runnable_total\":" << runnable
        << ",\"runnable_global\":" << global
        << ",\"fibers_alive\":" << fibers
        << ",\"steal_ratio_pct\":" << Fmt(steal_ratio, 2)
        << ",\"metrics\":{"
        << "\"task_runs\":" << metrics.task_runs
        << ",\"task_completions\":" << metrics.task_completions
        << ",\"fiber_resume_ns\":" << metrics.fiber_resume_ns
        << ",\"local_queue_pops\":" << metrics.local_queue_pops
        << ",\"steal_pops\":" << metrics.steal_pops
        << ",\"steal_runnext\":" << metrics.steal_runnext
        << ",\"runnext_pushes\":" << metrics.runnext_pushes
        << ",\"runnext_pops\":" << metrics.runnext_pops
        << ",\"runnext_displaced\":" << metrics.runnext_displaced
        << ",\"inbox_pushes\":" << metrics.inbox_pushes
        << ",\"inbox_pops\":" << metrics.inbox_pops
        << ",\"affinity_wakes\":" << metrics.affinity_wakes
        << ",\"pinned_redirects\":" << metrics.pinned_redirects
        << ",\"same_machine_resumes\":" << metrics.same_machine_resumes
        << ",\"cross_machine_resumes\":" << metrics.cross_machine_resumes
        << "}"
        << ",\"events\":{\"started\":" << counters.started
        << ",\"suspended\":" << counters.suspended
        << ",\"completed\":" << counters.completed
        << ",\"failed\":" << counters.failed
        << ",\"cancelled\":" << counters.cancelled << "}"
        << ",\"sysmon\":{\"detached_machines\":" << sysmon.detached_machines
        << ",\"long_syscalls\":" << sysmon.long_syscalls
        << ",\"replacement_machines\":" << sysmon.replacement_machines
        << ",\"blocking_machines\":" << sysmon.blocking_machines
        << ",\"parked_machines\":" << sysmon.parked_machines << "}"
        << ",\"curves\":{";
    const auto write_curve = [&out](const char* name,
                                    const std::vector<double>& values,
                                    int precision) {
        out << "\"" << name << "\":[";
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (i != 0) {
                out << ",";
            }
            out << Fmt(values[i], precision);
        }
        out << "]";
    };
    write_curve("runnable", curves.runnable, 0);
    out << ",";
    write_curve("fibers_alive", curves.fibers_alive, 0);
    out << ",";
    write_curve("steal_rate", curves.steal_rate, 1);
    out << ",";
    write_curve("park_rate", curves.park_rate, 1);
    out << ",";
    write_curve("thread_count", curves.thread_count, 0);
    out << "}";
    return out.str();
}

std::string SchedulerProbe::DebugSchedulerJson() {
    std::ostringstream out;
    out << "{\"ok\":true,\"schema\":\"go2cpp.demo01.scheduler/1\""
        << ",\"now_ns\":" << NowNs()
        << ",\"scheduler\":{" << SchedulerJson() << "}"
        << ",\"processors\":" << ProcessorsJson()
        << ",\"machines\":" << MachinesJson()
        << ",\"fibers\":" << FibersJson()
        << ",\"recent_events\":" << RecentEventsJson() << "}";
    return out.str();
}

}  // namespace demo01
