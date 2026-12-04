/**
 * @file scheduler_probe.hpp
 * @brief GMP 调度器实时探针：P/M/G 状态、runqueue、steal、park/wake、sysmon。
 *
 * 数据来源全部是基座公开只读接口：
 * - `Scheduler::processors()` / `machines()` / `DebugSnapshotTasks()`；
 * - `Scheduler::runnable_count()` / `global_runnable_count()`；
 * - `Scheduler::metrics()`（本地队列 vs 窃取、resume 耗时）；
 * - `SchedulerObserver` 事件（started / suspended / completed / failed /
 *   cancelled），回调里只做原子累加与定长环形记录。
 *
 * **不做任何推测**：拿不到的指标（例如「当前哪个 G 阻塞在哪个锁」）不编造，
 * JSON 里不出现该字段；sysmon 只汇总 `MachineSnapshot` 已公开的
 * `processor_detached` / `long_syscall_count` / `replacement`。
 */
#pragma once

#include "common.hpp"

#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 调度器事件累计计数（由 DemoObserver 维护，原子递增）。
struct EventCounters {
    std::uint64_t started{0};
    std::uint64_t suspended{0};
    std::uint64_t completed{0};
    std::uint64_t failed{0};
    std::uint64_t cancelled{0};
};

/// @brief 最近事件条目（UI 时间线）。
struct RecentEvent {
    std::uint64_t ts_ns{0};
    std::uint64_t gid{0};
    std::uint64_t mid{0};
    std::uint32_t pid{0};
    const char* type{"?"};
};

/// @brief 真实接入 SchedulerObserver：只累加计数 + 定长环形记录。
class DemoObserver final : public go2cpp::SchedulerObserver {
public:
    static constexpr std::size_t kRingSize = 48;

    void OnEvent(const go2cpp::SchedulerEvent& event) override;

    EventCounters Counters() const;
    /// @brief 最近事件（旧 → 新，最多 limit 条）。
    std::vector<RecentEvent> Recent(std::size_t limit) const;
    void Reset();

private:
    std::atomic<std::uint64_t> started_{0};
    std::atomic<std::uint64_t> suspended_{0};
    std::atomic<std::uint64_t> completed_{0};
    std::atomic<std::uint64_t> failed_{0};
    std::atomic<std::uint64_t> cancelled_{0};

    mutable std::mutex ring_mutex_;
    RecentEvent ring_[kRingSize];
    std::size_t ring_count_{0};
    std::size_t ring_next_{0};
};

/// @brief 500ms 采样的调度器曲线（每个点都是真实调用返回值）。
struct SchedulerCurves {
    std::vector<double> runnable;
    std::vector<double> fibers_alive;
    std::vector<double> steal_rate;
    std::vector<double> park_rate;
    std::vector<double> thread_count;
};

/// @brief 调度器探针：快照序列化 + 周期采样。
class SchedulerProbe {
public:
    SchedulerProbe(go2cpp::Scheduler& scheduler, DemoObserver& observer);
    ~SchedulerProbe();

    SchedulerProbe(const SchedulerProbe&) = delete;
    SchedulerProbe& operator=(const SchedulerProbe&) = delete;

    /// @brief 启动 500ms 采样线程（幂等）。
    void Start();
    /// @brief 停止采样线程（幂等，join）。
    void Stop();

    /// @brief `/debug/scheduler`：只含调度器事实的 JSON。
    std::string DebugSchedulerJson();
    /// @brief `/api/snapshot` 中的 `scheduler` 段（含曲线）。
    std::string SchedulerJson();
    /// @brief P 列表 JSON。
    std::string ProcessorsJson();
    /// @brief M 列表 JSON（含 sysmon 标记）。
    std::string MachinesJson();
    /// @brief G 列表 JSON（最多 80 条）。
    std::string FibersJson();
    /// @brief 最近事件 JSON。
    std::string RecentEventsJson();

    /// @brief 清零事件计数与曲线（不重置调度器本身）。
    void ResetCounters();

    /// @brief 当前存活 G 总数（全量注册表计数）。
    std::uint64_t FibersAlive() const;

    /// @brief 最近一次采样到的 sysmon 汇总。
    struct SysmonStats {
        std::uint64_t detached_machines{0};
        std::uint64_t long_syscalls{0};
        std::uint64_t replacement_machines{0};
        std::uint64_t blocking_machines{0};
        std::uint64_t parked_machines{0};
    };
    SysmonStats Sysmon() const;

    SchedulerCurves Curves() const;

private:
    struct SampleState {
        std::uint64_t steal_pops{0};
        std::uint64_t local_pops{0};
        std::uint64_t task_runs{0};
        std::uint64_t suspended{0};
        std::uint64_t last_ns{0};
    };

    void SampleOnce();
    static const char* PStateName(go2cpp::scheduler::PState state);
    static const char* MStateName(go2cpp::scheduler::MState state);
    static const char* GStateName(go2cpp::scheduler::GState state);

    go2cpp::Scheduler& scheduler_;
    DemoObserver& observer_;

    mutable std::mutex sample_mutex_;
    SampleState last_sample_;
    RingBuffer runnable_curve_{kHistoryPoints};
    RingBuffer fibers_curve_{kHistoryPoints};
    RingBuffer steal_curve_{kHistoryPoints};
    RingBuffer park_curve_{kHistoryPoints};
    RingBuffer thread_curve_{kHistoryPoints};
    std::atomic<bool> stop_sampler_{false};
    std::thread sampler_;
    bool started_{false};
};

}  // namespace demo01
