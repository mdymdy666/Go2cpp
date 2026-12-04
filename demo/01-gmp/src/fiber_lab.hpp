/**
 * @file fiber_lab.hpp
 * @brief Fiber 实验：一次起 100 / 1,000 / 10,000 个 G，对比「理论串行 vs 实际并发」。
 *
 * ## 这个实验证明什么
 *
 * 同一份业务函数（模拟 IO 的 sleep + 固定次数依赖链计算）分别用两种方式执行：
 *
 * 1. **串行基线**：在当前 Fiber 上顺序执行 3 次样本，取中位数作为「单次成本」，
 *    乘以 N 得到**理论串行耗时**（不真跑 N 次串行，否则 10,000 × 20ms = 200s）；
 * 2. **并发执行**：`Scheduler::spawn` N 个 Fiber，每个执行一次同样的业务函数，
 *    用 `sync::WaitGroup` 汇合，测真实墙钟时间。
 *
 * 加速比 = 理论串行 / 实际并发：
 * - `io` 模式（sleep 占主导）：sleep 在 Fiber 上被 hook 成 park，M 被释放，
 *   加速比接近 N（受 OS 定时器与 CPU 上限约束，通常几十到几百倍）；
 * - `cpu` 模式（计算占主导）：只有 4 个 P 真正并行，加速比上限约 4；
 * - 若实测加速比低于理论，如实标注——不做任何「美化系数」。
 *
 * 所有耗时都是 `steady_clock` 实测；`serial_est_ms` 是外推值，JSON 里字段名
 * 明确写 `estimate`，避免与实测混淆。
 */
#pragma once

#include "common.hpp"

#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace demo01 {

/// @brief 一次 Fiber 实验的完整结果。
struct FiberRun {
    std::string at;
    std::uint64_t n{0};
    std::string mode{"io"};
    std::uint64_t sleep_ms{0};
    std::uint64_t work_iters{0};
    double serial_sample_ms{0.0};
    double serial_estimate_ms{0.0};
    double spawn_ms{0.0};
    double wall_ms{0.0};
    double speedup{0.0};
    double per_fiber_us{0.0};
    std::uint64_t completed{0};
    bool deadline_hit{false};
    std::string note;
};

/// @brief Fiber 实验台。
class FiberLab {
public:
    explicit FiberLab(go2cpp::Scheduler& scheduler);
    ~FiberLab();

    FiberLab(const FiberLab&) = delete;
    FiberLab& operator=(const FiberLab&) = delete;

    /// @brief 启动一次实验；已有实验在跑时返回 false 并给出原因。
    bool Start(std::uint64_t n, const std::string& mode, std::uint64_t sleep_ms,
               std::uint64_t work_iters, std::string* message);
    /// @brief 清空历史（不打断正在跑的实验）。
    void Reset();

    bool Running() const;
    std::string StatusJson();

    /// @brief 启动 500ms 采样线程（完成速率曲线）。
    void StartSampler();
    void StopSampler();

private:
    void RunOnce(FiberRun run);

    go2cpp::Scheduler& scheduler_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> submitted_{0};
    std::atomic<std::uint64_t> completed_{0};
    std::atomic<std::uint64_t> peak_inflight_{0};
    std::atomic<std::uint64_t> inflight_{0};

    mutable std::mutex mutex_;
    FiberRun last_;
    std::deque<FiberRun> history_;
    std::deque<double> rate_history_;

    RingBuffer completed_rate_{kHistoryPoints};
    std::atomic<bool> stop_sampler_{false};
    std::thread sampler_;
    bool sampler_started_{false};
    std::uint64_t last_completed_{0};
};

/// @brief 业务函数：模拟一次「IO 等待 + 计算」，供串行基线与并发 Fiber 共用。
/// @details 必须是纯函数式副作用（只写 sink 原子），保证两种执行方式的工作量
///          完全一致；`sleep_ms=0` 时退化为纯 CPU。
void SimulateIoWork(std::uint64_t sleep_ms, std::uint64_t work_iters);

/// @brief 纯 CPU 依赖链累加；noinline 防止被优化掉。
double BusyAccumulate(std::uint64_t iterations);

}  // namespace demo01
