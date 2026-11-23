#pragma once

#include <cstddef>
#include <cstdint>

namespace go2cpp {

class Fiber;

namespace scheduler {
class Scheduler;
class Task;
}  // namespace scheduler

/// @file worker_context.hpp
/// @brief 方案 B（fiber TLS 去 C++ TLS）的每 worker 执行上下文载体。
///
/// ## 为什么要它
///
/// MinGW-w64 把 `thread_local` 实现为 emutls：每次访问都要调用
/// `__emutls_get_address`（一次函数调用 + guard 检查）。Fiber 切换热路径
/// 一次 park/wake 往返原本要读写十几处 TLS，在 Windows 上这部分开销
/// 远超切换本身。方案 B 把「每个 worker 线程只有一份」的状态收进这个
/// 结构体：worker_loop 在栈上持有一个实例，沿 `Task::run(WorkerContext&)`
/// 显式传递，热路径读写局部引用，不再访问 TLS。
///
/// ## 生命周期与所有权
///
/// - 由 worker 线程的 `Scheduler::worker_loop` 栈帧拥有，与 worker 同生共死；
/// - 只在**拥有它的 worker 线程**上读写，不跨线程共享，因此不需要原子；
/// - `current` 指向当前正在该线程上运行的 Fiber（不在 Fiber 中时为 nullptr），
///   由上下文切换点更新；本结构不拥有 Fiber。
///
/// ## 批 1 范围
///
/// 本批只启用 `current`（`s_current_fiber` 的替代）与身份字段的播种；
/// `scheduler/task/machine_id/processor_id/thread_hash/errno_slot` 等字段
/// 已预留，由后续批次逐步接管（见 docs/reports/t3/fiber-tls-plan-b.md §4）。
struct WorkerContext {
    /// 所属调度器；worker 生命周期内恒定。
    scheduler::Scheduler* scheduler = nullptr;
    /// 当前正在本 worker 线程上运行的 Fiber；不在 Fiber 中时为 nullptr。
    Fiber* current = nullptr;
    /// 当前 worker 的 M id（0 表示尚未绑定，与 `t_machine_id` 同义）。
    std::uint64_t machine_id = 0;
    /// 当前 worker 的 P id（与 `t_processor_id` 同义）。
    std::uint32_t processor_id = 0;
    /// 当前正在运行的 Task（批 2 起替代 `t_task_raw`）。
    scheduler::Task* task = nullptr;
    /// 本 worker 线程 `std::thread::id` 的哈希（worker 启动时算一次）。
    std::size_t thread_hash = 0;
    /// 本线程 errno 槽缓存（批 3 起替代 `t_errno_slot`）。
    int* errno_slot = nullptr;
    /// 是否处于 IO 空闲轮询（批 3 起替代 `t_in_idle_poll`）。
    bool in_idle_poll = false;
};

}  // namespace go2cpp
