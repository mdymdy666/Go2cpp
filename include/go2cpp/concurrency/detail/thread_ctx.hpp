/**
 * @file thread_ctx.hpp
 * @brief 线程级运行时上下文（fiber TLS 方案 C：每线程只保留一个 TLS 指针）。
 *
 * ## 为什么需要这一层
 *
 * fiber park/wake 热路径原本直接访问 11 个平凡 `thread_local`
 * （`s_current_fiber` / `t_scheduler` / `t_machine_id` 等）。Linux 上
 * general-dynamic 模型每次访问是一次 `__tls_get_addr`；MinGW 上即使加了
 * `tls_model("initial-exec")` 也仍走 emutls，每次访问是
 * `lea .data; call __emutls_get_address; 解引用`，实测约 8ns/次。
 * 一次 park+wake 往返约 33 次访问，cap0 每个 message 两个往返约 60 次。
 *
 * 方案 C：把这 11 个字段并进一个每线程堆对象 `ThreadCtx`，TLS 里只留一个
 * 指针。热函数入口取一次 `ThreadContext()`（一次 TLS 读），之后字段访问
 * 退化成普通内存读写；原来「每个变量各付一次 TLS 查找」被摊薄成一次。
 *
 * ## 生命周期与 MinGW 约束
 *
 * - 堆对象惰性创建、**故意不析构**：与 `ThreadStackPool` / `ThreadFiberBin`
 *   同一取舍。MinGW-w64 的 emutls 块由 libgcc_s 的 TLS 回调先于 C++
 *   `thread_local` 析构释放，非平凡析构会踩已 free 的块（gdb 实证：
 *   `__mingwthr_run_key_dtors` 后块内容为 0xFEEEFEEE）。指针本身没有析构。
 * - 因此 `ThreadCtx` 的字段必须都是「可平凡丢弃」的：裸指针 + POD。唯一
 *   的堆对象是 `std::shared_ptr<Task>* task_slot`，槽由 `t_task()` 惰性
 *   new 且同样不析构（保持改造前语义，见 scheduler.cpp 的注释）。
 * - `ThreadContext()` 里的 `static thread_local` 是 inline 函数的静态局部
 *   变量：C++17 保证跨 TU 唯一，fiber.cpp 与 scheduler.cpp 看到同一个
 *   对象，这是「每线程只有 1 个 TLS 变量」的前提。
 *
 * ## 线程迁移
 *
 * 每个字段的语义仍然是「当前 OS 线程的值」：Fiber 迁移到另一个 M 后，
 * 在新 M 上读到的自然是新线程的上下文。因此持有 `ThreadCtx&` 引用时
 * **不能跨越 OS 线程边界**——本项目的 resume/suspend 都在调用者线程内
 * 完成切换（Windows 后端甚至禁止跨线程切换），引用在单次 park/wake
 * 内部有效。
 *
 * ## 兼容别名
 *
 * 调用点数量远多于热函数。fiber.cpp / scheduler.cpp 用宏把原变量名映射
 * 到本结构字段，冷路径无需逐个改写；只有真正热、且同一函数内多次访问的
 * 位置才显式取一次 `ThreadContext()` 复用，见各文件内的 `tls` 局部引用。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

#include "go2cpp/concurrency/fiber.hpp"

namespace go2cpp {

namespace scheduler {
class Scheduler;
class Task;
}  // namespace scheduler

namespace concurrency {
namespace detail {

/// @brief 每线程的运行时上下文；字段与改造前的同名 `thread_local` 一一对应。
///
/// 字段分组只是注释上的归属（fiber.cpp 用上半组、scheduler.cpp 用下半组），
/// 结构本身对两个模块都可见：拆成两个对象就会重新引入第二个 TLS 指针，
/// 方案 C 的收益正是「一次 TLS 读换来整组字段」。
struct ThreadCtx {
    // ---- fiber.cpp ----
    /// @brief 当前线程正在运行的 Fiber；nullptr 表示线程根上下文。
    Fiber* current_fiber = nullptr;
    /// @brief 当前线程正在使用的可增长栈边界（`FiberStack*`，fiber.cpp 私有类型）。
    ///
    /// 用 `void*` 是因为 `FiberStack` 定义在 fiber.cpp 的匿名命名空间里，
    /// 头文件无法引用；fiber.cpp 通过宏做类型还原。
    void* current_growable_stack = nullptr;
    /// @brief 当前 OS 线程 `std::thread::id` 哈希缓存（0 表示尚未计算）。
    std::size_t thread_hash = 0;
    /// @brief 没有运行真实 Fiber 时，线程根上下文的执行绑定元数据。
    FiberExecutionBinding main_execution{};
    /// @brief 当前线程 errno 槽地址缓存（`__errno_location` 结果）。
    int* errno_slot = nullptr;

    // ---- scheduler.cpp ----
    /// @brief 当前线程所服务的 Scheduler（仅 worker 线程非空）。
    scheduler::Scheduler* scheduler = nullptr;
    /// @brief `t_task` 的裸指针镜像，`current_task_ptr()` 的唯一数据源。
    scheduler::Task* task_raw = nullptr;
    /// @brief `t_task` 的 shared_ptr 槽（惰性创建、线程退出不析构）。
    std::shared_ptr<scheduler::Task>* task_slot = nullptr;
    /// @brief 当前 M 编号（0 表示非受管线程）。
    std::uint64_t machine_id = 0;
    /// @brief 当前 P 编号。
    std::uint32_t processor_id = 0;
    /// @brief 当前线程是否处在 worker 的 IO 空闲轮询里。
    bool in_idle_poll = false;
};

#if defined(__GNUC__) || defined(__clang__)
// 与改造前各文件使用的模型一致：本库随可执行文件在启动时加载（DT_NEEDED），
// initial-exec 可把访问退化成一条 fs/gs 段读；若未来改为 dlopen 插件，
// 必须回退 general-dynamic。
#define GO2CPP_THREAD_CTX_TLS __attribute__((tls_model("initial-exec")))
#define GO2CPP_THREAD_CTX_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define GO2CPP_THREAD_CTX_TLS
#define GO2CPP_THREAD_CTX_UNLIKELY(x) (x)
#endif

/// @brief 返回当前线程的上下文（首次调用惰性创建，线程退出不析构）。
/// @return 线程级上下文引用；OOM 时退回进程级静态兜底，绝不返回悬空引用。
/// @note 这是方案 C 里**唯一**的 TLS 变量；热路径请在本函数入口取一次引用
///       后复用，不要在循环里反复调用。
///
/// ## 跨 DSO 的唯一性（这是本方案最关键的实现约束）
///
/// inline 函数的函数局部 static 在**每个 DSO 里各有一份**。fiber 与
/// scheduler 是两个独立共享库（libgo2cpp_fiber / libgo2cpp_scheduler），
/// 若把「返回上下文」的实现直接放进头文件，两边会各自创建一份 ThreadCtx：
/// scheduler 写自己的 `scheduler` 字段、fiber 读自己的 `current_fiber`，
/// 上下文立刻分裂且没有任何编译期报错。`FiberLocal` 的 `ThreadValues()`
/// 出于同样原因定义在 fiber_local.cpp 而不是头文件里。
///
/// 两个平台的「唯一」手段不同：
///
/// - **POSIX**：TLS 变量本身按符号解析，`extern thread_local` 在动态链接器
///   眼里就是同一个对象。把它声明成 initial-exec 后，每个 DSO 的访问都退化
///   成一条 fs 段读——零函数调用，这正是方案 C 想要的形态。
/// - **Windows/MinGW**：emutls 变量是**模块私有**的，跨 DLL 的
///   `extern thread_local` 拿不到同一份存储。因此改用一个导出函数
///   （定义在 fiber.cpp），所有 DLL 都调用它；一次普通 call 约 1ns，
///   相比 emutls 的 8ns 仍是净收益，且语义正确。
#if defined(_WIN32)

ThreadCtx& ThreadContext() noexcept;

#else

/// @brief 全进程唯一的线程上下文指针（定义在 fiber.cpp）。
// 用 GNU `__thread` 而不是 C++ `thread_local`：后者允许动态初始化，跨 DSO
// 访问时 GCC 会在**每个**访问点生成 `__tls_init` 保护检查（mov/test/call，
// 见 objdump 里的 "TLS init function for ..."），把一条 fs 读放大成一次
// 间接调用检查。指针只需要零初始化，`__thread` 没有这个负担。
extern __thread ThreadCtx* t_thread_ctx GO2CPP_THREAD_CTX_TLS;

/// @brief 首次访问的慢路径（惰性创建 + OOM 兜底），定义在 fiber.cpp。
ThreadCtx& ThreadContextSlow() noexcept;

/// @brief 返回当前线程的上下文。
/// @details 热路径只有「一次 fs 段读 + 一个 unlikely 分支」：慢路径整体拆到
///          noinline 的 ThreadContextSlow，避免 new / 静态局部把本函数撑大而
///          失去内联机会（那会让每次访问变成一次真实 call，抵消全部收益）。
inline ThreadCtx& ThreadContext() noexcept {
    ThreadCtx* ctx = t_thread_ctx;
    if (GO2CPP_THREAD_CTX_UNLIKELY(ctx == nullptr)) {
        return ThreadContextSlow();
    }
    return *ctx;
}

#endif

}  // namespace detail
}  // namespace concurrency
}  // namespace go2cpp
