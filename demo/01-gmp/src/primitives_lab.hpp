/**
 * @file primitives_lab.hpp
 * @brief 并发原语全家桶压测：Mutex / RWMutex / ConditionVariable /
 *        WaitGroup / Channel / Future。
 *
 * 每个原语都在**真实 Scheduler** 上跑：worker 是 `Scheduler::spawn` 出来的
 * Fiber，等待走基座 park/wake，不是线程池假并发。指标全部来自原子计数：
 * - ops：完成的操作数；
 * - timeouts：带超时等待失败次数（100ms 预算内没拿到锁/没收到值）；
 * - avg_wait_ms / max_wait_ms：每次等待（加锁、收消息、等 Future）的耗时；
 * - ops_per_sec：500ms 采样线程按两次快照差值折算的瞬时速率；
 * - rate：最近 120 个采样点，供 UI 画曲线。
 *
 * 另外提供「一键压测」：5 个固定场景顺序执行（各 5s 预算），结果进历史表。
 * 与 demo03 的差异：本 demo 与调度器探针共享同一个 500ms 采样节拍，压测
 * 过程中可以同时观察 runnable / steal / park 曲线，证明负载真的压在 GMP 上。
 */
#pragma once

#include "common.hpp"

#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 一个原语的三类指标。
struct PrimitiveMetrics {
    std::atomic<std::uint64_t> ops{0};
    std::atomic<std::uint64_t> timeouts{0};
    std::atomic<std::uint64_t> errors{0};
    std::atomic<std::uint64_t> wait_ns{0};
    std::atomic<std::uint64_t> max_wait_ns{0};

    void Reset();
    void AddOp();
    void AddTimeout();
    void AddError();
    void AddWait(std::uint64_t ns);
};

/// @brief 单个原语的运行状态。
struct PrimitiveState {
    std::string key;
    std::string label;
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<double> last_run_ms{0.0};
    std::atomic<std::uint64_t> generation{0};
    PrimitiveMetrics metrics;
    RingBuffer rate{kHistoryPoints};
    std::string note;
};

/// @brief 一次原语压测的结果。
struct PrimitiveOutcome {
    std::uint64_t ops{0};
    std::uint64_t timeouts{0};
    std::uint64_t errors{0};
    double elapsed_ms{0.0};
    bool deadline_hit{false};
};

/// @brief 一键压测的历史行。
struct PresetItem {
    std::string name;
    std::atomic<int> status{0};  // 0=待跑 1=运行中 2=完成
    std::atomic<std::uint64_t> ops{0};
    std::atomic<std::uint64_t> timeouts{0};
    std::atomic<double> elapsed_ms{0.0};
};

/// @brief 并发原语实验台。
class PrimitiveLab {
public:
    explicit PrimitiveLab(go2cpp::Scheduler& scheduler);
    ~PrimitiveLab();

    PrimitiveLab(const PrimitiveLab&) = delete;
    PrimitiveLab& operator=(const PrimitiveLab&) = delete;

    static constexpr int kPrimitiveCount = 6;
    static constexpr int kPresetCount = 5;
    static constexpr char kKeys[kPrimitiveCount][12] = {
        "mutex", "rwmutex", "condvar", "waitgroup", "channel", "future"};

    /// @brief 启动一个原语的压测；key ∈ mutex/rwmutex/condvar/waitgroup/channel/future。
    bool Start(const std::string& key, std::uint64_t n, std::uint64_t concurrency,
               std::string* message);
    /// @brief 请求停止（worker 在下一个检查点退出）。
    void Stop(const std::string& key);
    /// @brief 清空所有指标与历史（正在跑的除外）。
    void Reset();
    /// @brief 一键压测：5 个固定场景顺序执行。
    bool StartPreset(std::string* message);

    std::string StatusJson();
    /// @brief 供 `/api/snapshot` 顶层使用的简表。
    std::string SummaryJson();

    void StartSampler();
    void StopSampler();

    /// @brief 底层调度器（供独立场景复现使用）。
    go2cpp::Scheduler& scheduler() { return scheduler_; }

private:
    PrimitiveState* Find(const std::string& key);
    int IndexOf(const std::string& key) const;

    go2cpp::Scheduler& scheduler_;
    std::array<PrimitiveState, kPrimitiveCount> states_;
    std::array<PresetItem, kPresetCount> preset_;

    std::atomic<bool> preset_running_{false};
    std::atomic<int> preset_done_{0};

    mutable std::mutex mutex_;
    std::thread sampler_;
    std::atomic<bool> stop_sampler_{false};
    bool sampler_started_{false};
    std::uint64_t previous_ops_[kPrimitiveCount] = {0};
    std::uint64_t previous_generation_[kPrimitiveCount] = {0};
};

/// @brief 在 lab 的调度器上跑一次单场景（不走 Lab 的运行中互斥）。
PrimitiveOutcome RunPrimitiveScenario(PrimitiveLab& lab, int primitive,
                                       std::uint64_t n, std::uint64_t concurrency);

}  // namespace demo01
