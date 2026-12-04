/**
 * @file all_scenarios.hpp
 * @brief 「一键跑全部场景」：顺序执行锁对照 + 双运行时对照，输出可复算的并排表。
 *
 * ## 为什么需要它
 *
 * 单点按钮一次只证明一件事，评委/面试官会问「你把两边的数字放一起给我看」。
 * 本模块在后台线程里按固定顺序跑：
 *
 * 1. `LockCompare::Start(n, concurrency)` —— `sync::Mutex` vs `std::mutex`；
 * 2. 等它结束（轮询 `LockCompare::Running()`，不 sleep 主线程）；
 * 3. `RuntimeBench::Start(conc, n, "io", ms, work)` —— GMP vs bento 同端点；
 * 4. 等它结束（轮询 `RuntimeBench::Running()`）；
 * 5. 从两者的 `StatusJson()` 里解析真实结果，生成并排对照行。
 *
 * 每一行都带 `group / metric / left / right / unit / winner`，并附
 * `params`（n、concurrency、ms、work）与 `source`（哪个端点/哪次运行）。
 * 参数原样返回，任何人可以按 `params` 复跑同一组负载。
 *
 * ## 不伪造
 *
 * - 任一侧未完成 / 返回 0 时，行照样输出，`winner` 写 `null`，`note` 写明原因；
 * - `std::mutex` 侧停摆时 `completed` 就是 0，不补数；
 * - `Start()` 正在跑时返回 `busy`，不排队、不复用旧结果。
 *
 * @copyright MIT License
 */
#pragma once

#include "common.hpp"
#include "lock_compare.hpp"
#include "runtime_bench.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 一键全场景的运行参数（全部会原样回显，便于复算）。
struct ScenarioParams {
    std::uint64_t lock_n{500};
    std::uint64_t lock_conc{4};
    std::uint64_t bench_n{32};
    std::uint64_t bench_conc{8};
    std::uint64_t bench_ms{5};
    std::uint64_t bench_work{500};
};

/// @brief 并排对照的一行。
struct ScenarioRow {
    std::string group;   ///< "lock" / "bench"
    std::string metric;  ///< "ops" / "P50" / "throughput" / ...
    double left{0.0};
    double right{0.0};
    std::string unit;
    std::string left_label;
    std::string right_label;
    std::string winner;  ///< "left" / "right" / "tie" / ""（无法判定）
    std::string note;
};

/// @brief 一键全场景执行器。
class AllScenarios {
public:
    AllScenarios(LockCompare& lock_compare, RuntimeBench& bench);
    ~AllScenarios();

    AllScenarios(const AllScenarios&) = delete;
    AllScenarios& operator=(const AllScenarios&) = delete;

    /// @brief 启动（后台线程）；正在跑时返回 busy JSON。
    std::string Start(const ScenarioParams& params);
    /// @brief 当前状态 + 对照行 + 参数回显。
    std::string StatusJson();
    void Reset();
    bool Running() const;
    /// @brief 停机：置停止位并 join（不阻塞调用方太久，最多等一次轮询周期）。
    void Stop();

private:
    void Run(ScenarioParams params);
    bool WaitLockCompare(std::uint64_t timeout_ms);
    bool WaitBench(std::uint64_t timeout_ms);

    LockCompare& lock_compare_;
    RuntimeBench& bench_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::atomic<int> stage_{0};  ///< 0 idle / 1 lock / 2 bench / 3 done / 4 failed
    mutable std::mutex mutex_;
    ScenarioParams params_;
    std::vector<ScenarioRow> rows_;
    std::string started_at_;
    std::string finished_at_;
    std::string note_;
    std::string error_;
    std::uint64_t elapsed_ms_{0};
    std::thread worker_;
};

}  // namespace demo01
