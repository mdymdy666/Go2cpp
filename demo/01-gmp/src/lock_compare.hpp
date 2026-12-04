/**
 * @file lock_compare.hpp
 * @brief 教学对比：`sync::Mutex` vs `std::mutex`（同一负载、同一并发数）。
 *
 * ## 为什么要做这个对比
 *
 * `sync::Mutex` 认识 Fiber：竞争时调用 `LockFor` 会 park 当前 G（让出 M），
 * 其他 G 继续跑；`std::mutex` 只认识 OS 线程：竞争时阻塞的是**整个 M**。
 * 在 GMP 上，一个 M 上可能排着多个 G；持锁 G 若在临界区里发生调度点
 * （分配、日志、yield），std::mutex 侧的等锁 G 会把 M 卡死，持锁 G 再也
 * 排不上队——这是**必然结果**，不是 bug。
 *
 * 本实验如实展示这个差异：
 * - 两侧各跑同样的 n 次「加锁 → 计数 → yield → 解锁」；
 * - 记录每次加锁等待，输出 P50/P99/max 与 ops/s；
 * - std::mutex 侧放在独立线程 + 独立 Scheduler 上，超时未完成就 detach 并
 *   标记 `thread_leaked=true`，**不阻塞主服务**，也不伪造「都完成了」；
 * - 若 std::mutex 侧没有卡死（并发数不超过 M 数时可能完成），如实报告
 *   「本次未测出停摆」，不硬凑结论。
 */
#pragma once

#include "common.hpp"

#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace demo01 {

/// @brief 对比的一侧结果。
struct CompareSide {
    std::string runtime;
    std::uint64_t completed{0};
    std::uint64_t requested{0};
    double elapsed_ms{0.0};
    double ops_per_sec{0.0};
    double p50_us{0.0};
    double p99_us{0.0};
    double max_wait_us{0.0};
    bool deadline_hit{false};
    bool thread_leaked{false};
    std::string note;
};

/// @brief 一次对比的完整结果。
struct CompareRun {
    std::string at;
    std::uint64_t n{0};
    std::uint64_t concurrency{0};
    CompareSide sync_side;
    CompareSide std_side;
    std::string verdict;
};

/// @brief 锁对比实验台。
class LockCompare {
public:
    explicit LockCompare(go2cpp::Scheduler& scheduler);
    ~LockCompare();

    LockCompare(const LockCompare&) = delete;
    LockCompare& operator=(const LockCompare&) = delete;

    /// @brief 启动一次对比（后台线程执行，立即返回）。
    std::string Start(std::uint64_t n, std::uint64_t concurrency);
    /// @brief 当前状态 + 最近结果 + 历史。
    std::string StatusJson();
    void Reset();

    bool Running() const;

private:
    void Run(std::uint64_t n, std::uint64_t concurrency);

    go2cpp::Scheduler& scheduler_;
    std::atomic<bool> running_{false};
    /// std::mutex 侧已经泄漏过一个线程；后续实验不再堆积。
    std::atomic<bool> std_leaked_{false};
    mutable std::mutex mutex_;
    CompareRun last_;
    std::vector<CompareRun> history_;
    std::thread worker_;
};

}  // namespace demo01
