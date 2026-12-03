/**
 * @file fiber_thread_cache.hpp
 * @brief 线程级 Fiber 缓存的**显式**释放入口（运行时内部使用）。
 *
 * ## 为什么需要
 *
 * iber.cpp 把每线程的 FiberBin（已完成 Fiber 的对象池）与
 * StackCache（逐栈 mmap 缓存）实现为「平凡 TLS 指针 + 惰性分配」，
 * 目的是规避 MinGW emutls 的析构顺序问题（详见 fiber.cpp 顶部注释）。
 * 代价是：**线程退出时这些缓存不会被析构**。
 *
 * 对调度器的 M（OS 线程）而言这不是可选优化：GMP 会为阻塞补位反复
 * 创建/退休 M（实测 120s 内 7938 台），每台退役 M 都会把自己缓存里的
 * Fiber 与 8MiB 栈预留永久留在进程里，最终累积成数十 GB VmSize。
 *
 * 因此 M 的退出路径必须显式调用本函数，在自己的线程内把缓存还回去。
 * 这不是公开 API：只允许运行时内部（scheduler.cpp 的 worker_loop 尾部）
 * 调用，调用后本线程的缓存会被重新惰性创建。
 */
#pragma once

namespace go2cpp {
namespace detail {

/**
 * @brief 释放**当前线程**持有的 FiberBin 与栈缓存。
 *
 * ## 步骤
 * step1. 先析构 FiberBin：缓存中的 Fiber 析构会把各自栈归还到线程栈缓存
 *        （或 arena / 全局兜底池），因此顺序不能反。
 * step2. 再析构栈缓存：对仍留在 TLS 里的逐栈映射逐个 munmap，随后释放
 *        缓存对象本身。
 *
 * ## 并发/失败语义
 * - 只能在「本线程已不再执行任何 G」时调用（worker_loop 的退出路径）；
 * - noexcept：OOM 与 munmap 失败都不影响正确性，最坏只是少回收一段映射；
 * - 幂等：重复调用先把指针取走再析构，第二次是空操作。
 *
 * @return 无返回值（void）。
 */
void ReleaseThreadLocalFiberCaches() noexcept;

}  // namespace detail
}  // namespace go2cpp
