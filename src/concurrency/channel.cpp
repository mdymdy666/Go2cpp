/**
 * @file channel.cpp
 * @brief Channel 与 Select 的实现（Go 风格的协程间通信）。
 *
 * ## 模块定位
 *
 * Channel 是运行时里**唯一同时承担同步与数据传递**的原语：它既可以当
 * "队列"用（有缓冲），也可以当"会合点"用（无缓冲）。在 GMP 模型里它属于
 * 用户态的同步设施，**不经过调度器内部队列** —— 等待方是 park 在自己的
 * `ParkingCondition` 上，由 channel 在状态变化时主动唤醒。
 *
 * ## 这个文件承担什么
 *
 * 头文件 `channel.hpp` 定义了模板化的 `Channel<T>`（收发都在头里，因为要
 * 按类型实例化）；本文件只放**与类型无关**的部分：
 *
 * - 一组错误构造器（closed / already-closed / would-block / nil / timeout）：
 *   都返回**共享的静态 ErrorPtr**，让相同的错误可以按指针快速比较，
 *   而不用比字符串；
 * - `Select(...)`：多路复用核心，类型无关所以能从模板里抽出来。
 *
 * ## Select 的语义（Go 对齐 + 有值优先增强）
 *
 * - 多个 case 同时就绪时**随机选一个**（线程本地 xorshift 取探测起点，
 *   既保证公平、避免固定优先级饿死后面的 case，也避免全局游标争用）；
 * - 随机之上叠加**有值优先**（审计 D1 真正修复）：probe 会真正完成传输
 *   （recv 取走值、send 发出值），这类结果立刻返回；closed / nil / 构造
 *   失败不产生任何传输，先暂存，等本轮扫描确认没有可交付的值、也没有可
 *   完成的发送时才返回。因此「已关闭且空」的 case 不会遮蔽同一 select 中
 *   另一个通道的缓冲值。完整语义与取舍见 `docs/modules/select-semantics.md`；
 * - 有 `default` 且无 case 就绪时立刻走 default，不阻塞；
 * - 无 `default` 时注册到各 channel 的等待队列并 park，被任意一方唤醒后
 *   抢占式地"取走"结果 —— 多个 channel 同时唤醒它时只有一个能拿到；
 * - `Context` 取消与超时都会唤醒等待方并返回对应状态。
 */
#include "go2cpp/channel.hpp"

#include "go2cpp/fiber.hpp"
#include "go2cpp/logging/log.hpp"
#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <cstdio>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <thread>
#include <vector>

#include <cerrno>

#if defined(__linux__)
#include <ctime>
#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
// Windows 没有 futex，但内核提供同构的 `WaitOnAddress` / `WakeByAddress*`
// （Windows 8+）：原子比较 + 按地址唤醒、无所有权、内核按地址记账不丢唤醒。
// 封装见 `platform/futex.hpp`（含与 futex 的逐项语义对齐表）。
// **不**退回 std::mutex：它有所有权语义，Fiber 持锁后 park 会让同一条 OS
// 线程上的另一个 Fiber 把整条线程阻塞，持锁者永远无法恢复 —— 死锁。
#include "go2cpp/platform/futex.hpp"
#else
// 其它平台（macOS 等）既没有 futex 也没有 WaitOnAddress：保留原来的
// mutex + condition_variable 回退（只保证可编译与语义正确，不保证性能；
// 「notify 与 wait 入队之间丢唤醒」的窗口仍存在，见类型注释）。
#include <condition_variable>
#include <mutex>
#endif

namespace go2cpp {
namespace {

// H-10：普通线程上的阻塞 Channel 最终走 FUTEX_WAIT，会真的把整条 OS 线程
// 停住；在 worker 的非受管回调里调用还会占死一台 M。这个状态此前只能靠
// gdb 栈（WaitNative）发现。首次真正入睡前告警一次（每线程一次）：
// - 在 Fiber 中调用会在 ChannelBindManaged 里 park，不会走到这里；
// - 若阻塞确属有意，用 Scheduler::BlockingRegion 包住即可抑制告警。
void WarnNativeBlockingOnce() noexcept {
  static thread_local bool warned = false;
  if (warned || Scheduler::InBlockingRegion()) {
    return;
  }
  warned = true;
  // 只走 stderr，**不**再写日志系统：这条告警发生在「任意用户线程第一次
  // 阻塞等待」的时机，而 logging 的格式化缓冲是 `thread_local std::string`
  // （src/logging/log.cpp 的 LogItemWorker::Submit）。MinGW-w64 的 emutls
  // 块由 libgcc_s 的 TLS 回调先于 C++ `thread_local` 析构释放（gdb 实证：
  // __mingwthr_run_key_dtors → tls_callback/run_dtor_list），string 析构会
  // free 0xFEEEFEEE 垃圾指针 → 0xC0000374。告警的全部价值是「在卡住之前
  // 看见」，stderr 已经满足；避免由 concurrency 的诊断路径替用户线程
  // 初始化一份注定在退出时被破坏的日志 TLS 缓冲。
  std::fprintf(stderr,
               "[Channel] WARN: 在非 Scheduler 线程上阻塞等待（futex），"
               "会卡住当前线程；在 Fiber 中调用可让出执行权，或改用 "
               "TrySend/TryRecv/带超时的接口；若确属有意阻塞，请用 "
               "Scheduler::BlockingRegion 声明\n");
  std::fflush(stderr);
}

ErrorPtr make_channel_error(const char* message) noexcept {
  try {
    return NewError(message);
  } catch (...) {
    // 错误对象只用于诊断；分配失败时仍保持 channel 的状态机完整。
    return {};
  }
}

// Select 的探测起点：线程本地 xorshift32（审计 D4）。
//
// 旧实现用一个 `static std::atomic<std::size_t> cursor` 做 `fetch_add`：
// 每次 Select 都写同一条 cacheline，select 密集型多线程负载会在这里
// 线性化；而且它产生的是"确定轮转"，与文档承诺的"随机选一个"不符。
// 改为每线程独立随机序列后：
// - 热路径不再有跨线程共享写；
// - 200k 次 × 4 个就绪 case 的分布偏差远小于测试的 5% 容差，公平性不变。
//
// TLS 模型必须是 initial-exec：共享库里默认的 general-dynamic 模型会让
// 每次访问都调用 __tls_get_addr（实测 select 热路径多 ~15ns）；本库由
// DT_NEEDED 在进程启动时加载，initial-exec 是安全的。若未来需要支持
// dlopen 本库，需要回退 general-dynamic 或改为显示初始化。
std::size_t NextSelectOffset(std::size_t count) noexcept {
#if defined(__GNUC__)
  __attribute__((tls_model("initial-exec")))
#endif
  static thread_local std::uint32_t state = 0;
  if (state == 0) {
    const auto now = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto self = reinterpret_cast<std::uintptr_t>(&state);
    state = static_cast<std::uint32_t>(now) ^
            static_cast<std::uint32_t>(self) ^
            static_cast<std::uint32_t>(now >> 32) ^ 0x9e3779b9u;
    if (state == 0) {
      state = 0x6d2b79f5u;
    }
  }
  // xorshift32（Marsaglia）：周期 2^32-1，非零种子永不退化为 0。
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  // 2 的幂用掩码代替整数除法（select2/select4 等常见路径每轮省一次
  // div，约 7-9 ns @3GHz）；2^32 是 2 的幂的整数倍，掩码与原 % 同分布。
  if ((count & (count - 1)) == 0) {
    return static_cast<std::size_t>(state) & (count - 1);
  }
  return static_cast<std::size_t>(state) % count;
}

}  // namespace

namespace detail {

bool CanSpinWait() noexcept {
  // 仅「纯原生线程」允许在 channel 等待上做短自旋：
  // - 受管 Fiber 的 current_task 非空；此时自旋会占住 carrier M 线程，
  //   必须交给 Scheduler 走 park 路径；
  // - 手动 Fiber 没有 Scheduler 归属，ParkingCondition 会拒绝阻塞，
  //   自旋同样不应该发生（它会把 carrier 线程钉住）。
  return Scheduler::current_task_ptr() == nullptr && Fiber::Current() == nullptr;
}

namespace {

/// @brief 当前线程可用 CPU 是否只有一个（严格绑核 / 单核容器）。
///
/// 单核与多核的等待策略必须不同：多核上自旋有机会等到另一个核上的对端
/// 推进，自旋是有效等待；单核上对端必须先占用本线程的 CPU 才能推进，
/// 自旋只会推迟对端被调度。因此单核按「小步自旋 + 主动让出」调，而不是
/// 按「跨核自旋」调。affinity 只读取一次（函数内 static），热路径只多
/// 一次 guard 读。
bool SingleCpuAffinity() noexcept {
#if defined(__linux__)
  static const bool single = [] {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (::sched_getaffinity(0, sizeof(set), &set) == 0) {
      return CPU_COUNT(&set) <= 1;
    }
    return false;
  }();
  return single;
#else
  return false;
#endif
}

inline void CpuRelax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

#if defined(__linux__)
/// @brief 相对超时的 FUTEX_WAIT_PRIVATE。
/// @return 0 被唤醒；-1 且 errno 为 EAGAIN/ETIMEDOUT/EINTR 时由调用方重检。
int FutexWaitRelative(std::atomic<std::uint32_t>* word,
                      std::uint32_t expected,
                      const std::optional<ContextTimePoint>& deadline) noexcept {
  timespec rel{};
  const timespec* timeout = nullptr;
  if (deadline.has_value()) {
    const auto now = std::chrono::steady_clock::now();
    if (*deadline <= now) {
      errno = ETIMEDOUT;
      return -1;
    }
    const auto diff = std::chrono::duration_cast<std::chrono::nanoseconds>(
        *deadline - now);
    rel.tv_sec = static_cast<time_t>(diff.count() / 1000000000LL);
    rel.tv_nsec = static_cast<long>(diff.count() % 1000000000LL);
    timeout = &rel;
  }
  return static_cast<int>(
      ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word),
                FUTEX_WAIT_PRIVATE, expected, timeout, nullptr, 0));
}

#elif defined(_WIN32)

/**
 * @brief 相对超时 FUTEX_WAIT_PRIVATE 的 Windows 替身（WaitOnAddress）。
 *
 * 语义逐项对齐 Linux 分支（调用方 `ChannelWaitNative` 不需要平台分支）：
 * - **快速路径**：值已变 → 不入睡，立即返回 -1/`EAGAIN`（`ERROR_NOT_FOUND`）。
 *   与 futex 的 `EAGAIN` 同义：调用方重检谓词，不能当错误；
 * - **被唤醒** → 0（对应 WaitOnAddress 返回 TRUE）；
 * - **超时** → -1/`ETIMEDOUT`（`ERROR_TIMEOUT`）。注意 WaitOnAddress 在
 *   「比较失败」与「超时」两种情况下**返回值都是 FALSE**，必须读
 *   `GetLastError()` 区分——这是本函数最容易写错的一行；
 * - **EINTR**：Windows 没有可打断等待的系统信号，**不会**返回 EINTR
 *   （Linux 的 EINTR 分支在 Windows 上永远不会命中，保留判断无害）；
 * - **其它错误** → -1/`EINVAL`，调用方保守返回，绝不空转。
 *
 * ## 为什么不用 std::mutex + condition_variable（旧实现）
 * 1. `std::mutex` 有所有权：Fiber 持锁后 park 让出执行权，同一条 OS 线程上
 *    的另一个 Fiber 抢同一把锁会阻塞整条线程，持锁者再也无法恢复 → 死锁；
 * 2. 所有等待字共用一对 mutex+cv，只能 `notify_all`（广播）：每次唤醒
 *    O(等待者数)，且会惊起无关地址的等待者；
 * 3. `notify` 无需持锁即可调用，可落在「检查完 word」与「cv.wait 入队」之间
 *    → 丢唤醒；无超时的等待将永久挂起。futex / WaitOnAddress 由内核按地址
 *    比较与记账兜底，没有这个窗口。
 *
 * @param word [in] 等待字地址；不可为 nullptr，须与 `ChannelFutexWake` 一致。
 * @param expected [in] 期望值；不等时立即返回，不入睡。
 * @param deadline [in] 绝对超时（steady_clock）；`nullopt` = 无限（映射 INFINITE）。
 * @return 0 被唤醒；-1 且 errno ∈ {EAGAIN, ETIMEDOUT, EINVAL}，调用方按原逻辑重检。
 */
int FutexWaitRelative(std::atomic<std::uint32_t>* word,
                      std::uint32_t expected,
                      const std::optional<ContextTimePoint>& deadline) noexcept {
  switch (platform::FutexWaitWord(word, expected, deadline)) {
    case platform::FutexWaitOutcome::kWoken:
      return 0;
    case platform::FutexWaitOutcome::kValueChanged:
      errno = EAGAIN;
      return -1;
    case platform::FutexWaitOutcome::kTimedOut:
      errno = ETIMEDOUT;
      return -1;
    case platform::FutexWaitOutcome::kUnavailable:
      // 理论不可达：FutexWaitWord 在 API 缺失时已内部降级为有界退避。
      // 保留显式分支，避免将来把降级移出封装层时静默返回 0（假唤醒）。
      errno = ENOSYS;
      return -1;
    case platform::FutexWaitOutcome::kInvalidArgument:
    default:
      errno = EINVAL;
      return -1;
  }
}

#else  // 其它平台（macOS 等）：保留原 mutex + condition_variable 回退

/// @brief 非 Linux 降级：全局 mutex + condition_variable 复现 futex 语义。
/// @details 只要求语义正确、不要求 Windows 性能：所有等待者共享同一把
///          互斥量与同一个 cv，`notify_all` 可能唤醒无关等待者，但每个
///          等待者醒来后都会重检自己的 `word`，因此不会丢唤醒、也不会
///          把「值未变」误判成「已被唤醒」。
std::mutex& NativeWaitMutex() noexcept {
  static std::mutex mutex;
  return mutex;
}

std::condition_variable& NativeWaitCv() noexcept {
  static std::condition_variable cv;
  return cv;
}

/// @brief 相对超时的 futex 等待的非 Linux 替身。
/// @return 0 值已变或被唤醒；-1 且 errno 为 EAGAIN/ETIMEDOUT（调用方重检）。
int FutexWaitRelative(std::atomic<std::uint32_t>* word,
                      std::uint32_t expected,
                      const std::optional<ContextTimePoint>& deadline) noexcept {
  std::unique_lock<std::mutex> lock(NativeWaitMutex());
  if (word->load(std::memory_order_acquire) != expected) {
    errno = EAGAIN;
    return -1;
  }
  if (!deadline.has_value()) {
    NativeWaitCv().wait(lock, [word, expected] {
      return word->load(std::memory_order_acquire) != expected;
    });
    return 0;
  }
  if (!NativeWaitCv().wait_until(lock, *deadline, [word, expected] {
        return word->load(std::memory_order_acquire) != expected;
      })) {
    errno = ETIMEDOUT;
    return -1;
  }
  return 0;
}

#endif  // defined(__linux__) / defined(_WIN32) / 其它平台

}  // namespace

void ChannelFutexWait(std::atomic<std::uint32_t>* word,
                      std::uint32_t expected,
                      const std::optional<ContextTimePoint>& deadline) noexcept {
  (void)FutexWaitRelative(word, expected, deadline);
}

void ChannelFutexWake(std::atomic<std::uint32_t>* word) noexcept {
#if defined(__linux__)
  (void)::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word),
                  FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
#elif defined(_WIN32)
  // 单播：与 `FUTEX_WAKE_PRIVATE, 1` 等价。每个等待节点有**自己的**唤醒字
  // （`WaitNode::seq`），按地址 `WakeByAddressSingle` 不会惊动其它节点的
  // 等待者；广播只在 ParkingCondition 的广播字上需要（见 platform/futex.hpp）。
  //
  // 注意：futex 的 WAKE 返回「实际唤醒数」，`WakeByAddressSingle` 是 VOID。
  // 本项目没有任何调用点依赖这个数字（已 grep 全仓），因此这里不伪造返回值。
  platform::FutexWakeOne(word);
#else
  (void)word;
  // 唤醒全部：没有 per-word 关联，唤醒多余者无害（醒来会重检自己的 word）。
  NativeWaitCv().notify_all();
#endif
}

void ChannelWaitNative(WaitNodeBase* node,
                       const std::optional<ContextTimePoint>& deadline) noexcept {
  // 单核/严格绑核（taskset、单核容器）：对端只有在本线程让出 CPU 后才能
  // 推进，512 次 PAUSE 的自旋纯属推迟对端。改成 64 次预算 + 每 4 次 PAUSE
  // 主动让出一次，约一次调度往返即可命中（实测 taskset -c 2 下
  // 4.5µs → 1.25µs/op）；预算耗尽仍走下面的 futex park，久等场景不烧 CPU。
  // 多核保持原预算与 512 间隔：跨核自旋能真正等到对端推进。
  const bool single_cpu = SingleCpuAffinity();
  const int spin_limit = single_cpu ? 64 : SpinBudget();
  const unsigned yield_mask = single_cpu ? 3u : 511u;
  for (;;) {
    if (node->signal.load(std::memory_order_acquire) != 0) {
      return;
    }
    // 自旋覆盖「唤醒已在路上」的窗口；多核下预算由 park 时长反馈调整。
    bool spun_through = false;
    for (int i = 0; i < spin_limit; ++i) {
      if (node->signal.load(std::memory_order_acquire) != 0) {
        spun_through = true;
        break;
      }
      CpuRelax();
      if ((static_cast<unsigned>(i) & yield_mask) == yield_mask) {
        std::this_thread::yield();
      }
    }
    if (spun_through) {
      return;
    }
    if (deadline.has_value() &&
        std::chrono::steady_clock::now() >= *deadline) {
      return;
    }
    const std::uint32_t expected = node->seq.load(std::memory_order_acquire);
    if (node->signal.load(std::memory_order_acquire) != 0) {
      return;
    }
    // H-10：真正入睡前告警（自旋命中/已就绪的路径不会误报）。
    WarnNativeBlockingOnce();
    node->parked.store(1, std::memory_order_relaxed);
    if (node->signal.load(std::memory_order_acquire) != 0) {
      node->parked.store(0, std::memory_order_relaxed);
      return;
    }
    const auto park_start = std::chrono::steady_clock::now();
    const int rc = FutexWaitRelative(&node->seq, expected, deadline);
    node->parked.store(0, std::memory_order_relaxed);
    if (rc == 0) {
      ObserveParkDurationNs(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - park_start)
              .count());
      continue;
    }
    if (errno == EAGAIN || errno == EINTR || errno == ETIMEDOUT) {
      // 值已变/被信号打断/超时：交给下一轮循环重判 signal 与 deadline。
      continue;
    }
    // 其它错误：保守返回，让调用方按当前状态决定结果，绝不空转。
    return;
  }
}

bool ChannelBindManaged(WaitNodeBase* node) noexcept {
  Scheduler* const scheduler = Scheduler::current_scheduler();
  auto task = Scheduler::current_task();
  if (scheduler == nullptr || !task) {
    return false;
  }
  node->managed = true;
  node->scheduler = scheduler;
  node->task = task;
  return true;
}

bool ChannelParkOnce(WaitNodeBase* node) noexcept {
  auto* const scheduler = static_cast<Scheduler*>(node->scheduler);
  // 直接引用节点里已保活的 shared_ptr：不再为每次 park 构造临时
  // shared_ptr<Task>（原 static_pointer_cast 的 +1/−1 两次原子 RMW）。
  const std::shared_ptr<Task>& task = node->task;
  if (scheduler == nullptr || !task) {
    return false;
  }
  if (node->signal.load(std::memory_order_acquire) != 0) {
    return true;
  }
  if (task->cancellation_requested()) {
    return false;
  }
  const bool suspended = scheduler->park_wait(task);
  if (node->signal.load(std::memory_order_acquire) != 0) {
    return true;
  }
  if (task->cancellation_requested() ||
      (!suspended && !scheduler->is_running()) ||
      Scheduler::current_scheduler() != scheduler ||
      // current_task() 返回 shared_ptr 拷贝（一次 +1/−1 原子 RMW），这里
      // 只需要裸指针，改用零开销的 current_task_ptr()。
      Scheduler::current_task_ptr() != task.get()) {
    return false;
  }
  // 无关的唤醒许可/被动 unpark 都是 spurious：回到调用方重检后继续 park。
  return true;
}

void ChannelWakeManaged(WaitNodeBase* node) noexcept {
  auto* const scheduler = static_cast<Scheduler*>(node->scheduler);
  // 同 ChannelParkOnce：唤醒路径也直接引用节点内的 shared_ptr，零拷贝。
  const std::shared_ptr<Task>& task = node->task;
  if (scheduler == nullptr || !task) {
    return;
  }
  try {
    (void)scheduler->wake_or_cancel(task);
  } catch (...) {
  }
}

}  // namespace detail

ErrorPtr ChannelClosedError() noexcept {
  static const ErrorPtr error = make_channel_error("channel closed");
  return error;
}

ErrorPtr ChannelAlreadyClosedError() noexcept {
  static const ErrorPtr error = make_channel_error("channel already closed");
  return error;
}

ErrorPtr ChannelWouldBlockError() noexcept {
  static const ErrorPtr error = make_channel_error("channel operation would block");
  return error;
}

ErrorPtr ChannelNilError() noexcept {
  static const ErrorPtr error = make_channel_error("nil channel");
  return error;
}

ErrorPtr ChannelTimeoutError() noexcept {
  static const ErrorPtr error = make_channel_error("channel operation timed out");
  return error;
}

ErrorPtr ChannelNoSchedulerError() noexcept {
  static const ErrorPtr error = make_channel_error(
      "channel wait unsupported: current fiber has no scheduler");
  return error;
}

/**
 * @brief 在多个 channel 操作之间做多路复用（Go 的 `select`）。
 *
 * 主要功能：等待一组 case 中任意一个就绪，返回它的下标与结果；支持
 * default 分支、超时与 `Context` 取消。
 *
 * step1: **校验与预处理** —— 拒绝空 case 表、拒绝"不可复制值"的 case
 *        （那种情况应直接用 Send/Recv），确认至少有一个可用 case；
 *        把相对超时换算成绝对 deadline（饱和加法，避免溢出成"已过期"）。
 * step2: **探测阶段** —— 每轮用线程本地随机数取起始下标（近似 Go 的
 *        随机选择，保证公平），逐个调用 `probe()` 看是否已就绪；就绪则立即返回。
 *        探测完检查 `Context` 是否已取消（与 Go 一致：就绪与取消之间存在
 *        竞争，取消在"本轮无 case 获胜"之后才处理），再检查超时；
 *        有 default 就走 default。
 * step3: **注册阶段** —— 创建一个 `SelectWaitState` 并把所有 case arm 到
 *        各自 channel 的等待队列上。任一 arm 失败或抛异常，必须
 *        `Cancel()` + `disarm()` 完整回滚，否则会留下指向已返回 Select 的
 *        悬空节点，下一次发送会去唤醒一个不存在的等待者。
 * step4: **抢占结果** —— arm 之后要再 `Take()` 一次：在我们 arm 的同时
 *        可能有 channel 已经就绪并选了我们，这次 Take 就是把那个结果拿
 *        回来。Take 抛异常时不能当成"未发生"，要走统一拆除路径。
 * step5: **挂起等待** —— 注册 `Context` 完成回调（回调里 `Notify`），
 *        然后 park 直到被唤醒、超时或取消。
 * step6: **拆除与返回** —— 无论从哪条路径返回，都要移除 Context 回调并
 *        disarm 所有 case，保证不泄漏注册节点。
 */
namespace detail {

SelectResult SelectImpl(const SelectCase* case_data, std::size_t case_count,
                        const ContextPtr& context,
                        std::optional<ContextDuration> timeout) {
  // 直接消费调用方的栈上数组（initializer_list 的底层数组），不复制 case。
  const SelectCaseView cases(case_data, case_count);
  GO2CPP_DEBUG_EVENT(kChannelSelectEnter, GO2CPP_DEBUG_BOUND_TASK(),
                     static_cast<std::uint64_t>(cases.size()));
  if (cases.empty()) {
    return {SelectResult::kNoSelection, false, false, {},
            ContextChannelStatus::kInvalid, NewError("select has no cases")};
  }

  bool has_default = false;
  bool has_usable_case = false;
  for (const auto& item : cases) {
    if (item.unsupported) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kInvalid,
              NewError("channel select 不支持不可复制值；请直接使用 Send/Recv "
                       "或 SelectValue")};
    }
    has_default = has_default || item.is_default;
    has_usable_case = has_usable_case || item.is_default ||
                      item.HasProbe() ||
                      item.HasArm() ||
                      item.HasArmChecked();
  }
  if (!has_usable_case) {
    return {SelectResult::kNoSelection, false, false, {},
            ContextChannelStatus::kInvalid, NewError("select has no usable cases")};
  }
  const auto deadline =
      timeout.has_value()
          ? std::optional<ContextTimePoint>(detail::SaturatingDeadline(*timeout))
                           : std::nullopt;

  // step1 的一部分：统一的拆除器。Disarm 只负责清理，所以即使某个
  // 用户提供的 case 在拆除时抛异常，也不能阻止其余 channel 的注册项
  // 被移除 —— 否则会泄漏等待节点。
  //
  // 内建 channel case 的撤销同样遵守 select 锁序：先按 SelectLockKey 全序
  // 持有整组 channel 锁，在一个锁集内摘除全部等待节点（对齐 Go selectgo
  // 结尾的 sellock），再在锁外通知代际观察者；非 channel 的外部注册
  // （DoneCase/AfterCase）不参与 channel 锁序，放在锁外处理。
  // P1-②：disarm 必须 noexcept 且不得分配。锁集与通知列表在 arm 之前
  // 一次性构造/预留（此时还没有登记任何等待节点，分配失败直接返回是安全
  // 的）；之后 arm 与 disarm 复用同一对象：disarm 只做 Acquire/Release 和
  // 指针入栈，不再有 push_back/reserve 等可抛点。否则 disarm 抛异常会留下
  // 指向已返回 Select 的等待节点，后续 Wake 即 UAF。
  detail::SelectLockSet select_locks;
  std::vector<const SelectCase*> disarm_notifies;

  // 2 路纯 channel case 的展开快路径（对应 Go selectgo 的 2-case 常见形态，
  // 但省掉锁集构造/Add 与下标回绕）：只处理「probe 命中且真的完成了一次
  // 传输（kReady）」这一种情况——这与主循环「立即返回」的分支完全同义；
  // closed/deferred、default、context 取消等一律回落到通用路径重新探测
  // （未命中的 probe 无副作用，重复探测不改变可观察行为）。基准
  // select2 每轮都会命中，故这是热路径；非命中场景只多 1–2 次轻量 probe。
  if (case_count == 2 && !has_default) {
    const std::size_t start = NextSelectOffset(2);
    for (std::size_t n = 0; n < 2; ++n) {
      const std::size_t index = (start + n) & 1u;
      const SelectCase& item = cases[index];
      if (!item.HasProbe()) {
        continue;
      }
      SelectProbe probe;
      try {
        probe = item.vtable->probe(item.ctx);
      } catch (...) {
        return {SelectResult::kNoSelection, false, false, {},
                ContextChannelStatus::kInvalid, detail::ValueOperationError()};
      }
      if (probe.ready && probe.status == ContextChannelStatus::kReady) {
        return {index, true, probe.ok, std::move(probe)};
      }
    }
  }

  try {
    for (const auto& item : cases) {
      select_locks.Add(item.lock_entry);
    }
  } catch (...) {
    return {SelectResult::kNoSelection, false, false, {},
            ContextChannelStatus::kInvalid, detail::ValueOperationError()};
  }

  const auto disarm = [&select_locks, &disarm_notifies](
                          const detail::SelectCaseView& select_cases,
                          const std::shared_ptr<detail::SelectWaitState>& state) noexcept {
    disarm_notifies.clear();
    try {
      select_locks.Acquire();
    } catch (...) {
      // 理论不可达（entries 为 POD 且容量已预留）；即使抛出也不能阻止
      // 后续节点清理，否则会留下悬空等待节点。
    }
    for (const auto& item : select_cases) {
      if (!item.HasDisarmLocked()) {
        continue;
      }
      bool changed = false;
      try {
        changed = item.vtable->disarm_locked(item.ctx, state);
      } catch (...) {
        // 与单 case 版本一致：一个 case 的清理失败不能阻止其余清理。
        changed = false;
      }
      if (changed && item.HasNotifyChange()) {
        disarm_notifies.push_back(&item);
      }
    }
    select_locks.Release();
    for (const auto* notify : disarm_notifies) {
      try {
        notify->vtable->notify_change(notify->ctx);
      } catch (...) {
        // Disarm 只负责清理；通知观察者失败不能阻止其余清理。
      }
    }
    for (const auto& item : select_cases) {
      if (item.HasDisarmLocked()) {
        continue;
      }
      if (item.HasDisarm()) {
        try {
          item.vtable->disarm(item.ctx, state);
        } catch (...) {
          // Disarm 只负责清理。用户提供的 case 不能阻止其余 channel 注册项
          // 被移除。
        }
      }
    }
  };

  // 审计 D1 的补全：ctx 已取消、但本轮没有 channel case 就绪时，DoneCase
  // 的 cancel_probe 才是唯一的就绪分支。两条 context-done 返回路径（探测后、
  // 回滚后）在返回 kNoSelection 之前都必须给它一次机会；否则取消与回滚
  // 之间的窗口会返回 selected=false 的 kCancelled（基线同样可复现，
  // 约 0.03%/次）。
  const auto take_cancelled_case = [&]() -> std::optional<SelectResult> {
    if (!context || !context->IsDone()) {
      return std::nullopt;
    }
    for (std::size_t index = 0; index < cases.size(); ++index) {
      if (!cases[index].HasCancelProbe()) {
        continue;
      }
      try {
        auto probe = cases[index].vtable->cancel_probe(cases[index].ctx);
        if (probe.ready) {
          return SelectResult{index, true, probe.ok, std::move(probe)};
        }
      } catch (...) {
        // 取消探测只影响回滚路径；构造失败按未选中处理。
      }
    }
    return std::nullopt;
  };

  // step2 开始：主循环。每次重试都从线程本地的随机起点开始探测，近似 Go 的
  // 随机选择（per-P fastrand），避免"永远从下标 0 开始"导致后面的 case 被
  // 饿死；也不再有全局游标 cacheline 争用。
  //
  // D1 真正修复（有值/可发送优先）：probe 会真正完成一次传输（recv 取走值、
  // send 发出值），所以「有值」与「可发送」的结果必须立刻返回；而 closed /
  // nil / 构造失败这三种就绪结果**没有发生任何传输**，可以暂存到本轮扫描
  // 结束再决定。这样同一个 select 里「已关闭且空」的 case 不会遮蔽另一个
  // 通道的缓冲值 —— 只有确实没有可交付的值、也没有可完成的发送时，才把
  // 暂存的 closed 结果返回（审计 D1 的根因）。
  //
  // 注意这里只用现有的 probe 接口实现，不改变 SelectCase/SelectProbe 的
  // 布局：多 agent 共享工作树时，公共结构体的尺寸变化会让「旧库 + 新头」的
  // 增量构建在切换点崩溃（曾实测 SEGFAULT）。
  for (;;) {
    const std::size_t case_count = cases.size();
    const std::size_t offset = NextSelectOffset(case_count);
    std::size_t deferred_index = SelectResult::kNoSelection;
    SelectProbe deferred_probe;
    for (std::size_t n = 0; n < case_count; ++n) {
      // 下标回绕用「加后条件减」代替 ：case_count 是运行期
      // 值，取模会生成真除法（2 路 select 每轮 2 次 div ≈ 15 ns）。
      // offset 与 n 都 < case_count，故一次减法足够。
      std::size_t index = offset + n;
      if (index >= case_count) {
        index -= case_count;
      }
      if (cases[index].is_default || !cases[index].HasProbe()) {
        continue;
      }
      SelectProbe probe;
      try {
        probe = cases[index].vtable->probe(cases[index].ctx);
      } catch (...) {
        return {SelectResult::kNoSelection, false, false, {},
                ContextChannelStatus::kInvalid, detail::ValueOperationError()};
      }
      if (!probe.ready) {
        continue;
      }
      if (probe.status == ContextChannelStatus::kReady) {
        // 传输已经发生（有值 / 发送成功），必须立刻返回。
        GO2CPP_DEBUG_EVENT(kChannelSelect, GO2CPP_DEBUG_BOUND_TASK(),
                           static_cast<std::uint64_t>(index));
        return {index, true, probe.ok, std::move(probe)};
      }
      // closed / nil / invalid / cancelled：无副作用，延后到扫描结束。
      if (deferred_index == SelectResult::kNoSelection) {
        deferred_index = index;
        deferred_probe = std::move(probe);
      }
    }
    if (deferred_index != SelectResult::kNoSelection) {
      GO2CPP_DEBUG_EVENT(kChannelSelect, GO2CPP_DEBUG_BOUND_TASK(),
                         static_cast<std::uint64_t>(deferred_index));
      return {deferred_index, true, deferred_probe.ok, std::move(deferred_probe)};
    }

    // 已就绪的 channel 操作与取消之间存在竞争，语义与 Go 的 select 一致。
    // 本轮没有 channel case 获胜时，在 default 或休眠前检查取消状态。
    if (context && context->IsDone()) {
      if (auto cancelled = take_cancelled_case()) {
        return std::move(*cancelled);
      }
      const auto err = context->Err();
      const bool deadline_error = err && Is(err, DeadlineExceededError());
      return {SelectResult::kNoSelection, false, false, {},
              deadline_error ? ContextChannelStatus::kDeadlineExceeded
                             : ContextChannelStatus::kCancelled,
              err ? err : CanceledError()};
    }

    if (has_default) {
      for (std::size_t index = 0; index < cases.size(); ++index) {
        if (cases[index].is_default) {
          GO2CPP_DEBUG_EVENT(kChannelSelect, GO2CPP_DEBUG_BOUND_TASK(),
                             static_cast<std::uint64_t>(index));
          return {index, true, true, {}, ContextChannelStatus::kReady, {}};
        }
      }
    }

    if (deadline.has_value() &&
        std::chrono::steady_clock::now() >= *deadline) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kTimedOut, ChannelTimeoutError()};
    }
    if (core::ParkingCondition::FiberWaitUnsupported()) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kNoScheduler, ChannelNoSchedulerError()};
    }

    // step3 开始：注册阶段。为本次等待创建共享状态，然后把每个 case
    // arm 到对应 channel 的等待队列上。任何一个失败都必须完整回滚。
    //
    // 内建 channel case 走 Go selectgo 的 sellock 路径：先把所有参与 channel
    // 的锁按地址排序（SelectLockSet 内部去重），一次性持有整组锁，然后在
    // 锁内逐个「重验就绪 + 登记等待节点」。与逐 case 加锁/解锁相比：
    // - 两个 select 即使 case 顺序相反，加锁顺序也一致，不会形成锁序环；
    // - arm 阶段对其它线程是原子的，不存在「一半 case 已登记、另一半还没
    //   登记」的窗口被第三方 select 抢先交接。
    bool has_poll_case = false;
    // arm/disarm 期间的通知列表必须预留容量（disarm 是 noexcept 且不得分配）。
    // 放到这里而不是函数入口，是为了让「probe 一次命中」的快路径不分配。
    try {
      disarm_notifies.reserve(cases.size());
    } catch (...) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kInvalid, detail::ValueOperationError()};
    }
    auto wait_state = std::make_shared<detail::SelectWaitState>();
    // arm 在锁内推进 generation，通知必须等解锁后统一发出。通知列表复用
    // 函数级 `disarm_notifies`（已预留 cases.size() 个槽位，disarm 也用它），
    // 避免 arm/disarm 阶段再次分配。
    try {
      {
        select_locks.Acquire();
        for (std::size_t index = 0; index < cases.size(); ++index) {
          if (!cases[index].HasArmLocked()) {
            continue;
          }
          bool notify = false;
          const bool armed =
              cases[index].vtable->arm_locked(cases[index].ctx, wait_state, index, &notify);
          if (notify && cases[index].HasNotifyChange()) {
            disarm_notifies.push_back(&cases[index]);
          }
          if (!armed && !wait_state->IsSelected()) {
            throw std::runtime_error(
                "channel select case registration failed");
          }
        }
        select_locks.Release();
      }
      // 锁外通知：arm 在锁内推进了 generation，唤醒 WaitForChange 观察者。
      for (const auto* notify : disarm_notifies) {
        try {
          notify->vtable->notify_change(notify->ctx);
        } catch (...) {
          // 观察者通知失败不能阻止后续 arm/清理。
        }
      }
      disarm_notifies.clear();
      // 非 channel case（DoneCase/AfterCase/用户自定义）按原顺序 arm，
      // 它们各自管理外部事件源，不参与 channel 锁序。
      for (std::size_t index = 0; index < cases.size(); ++index) {
        if (cases[index].HasArmLocked()) {
          continue;
        }
        if (!cases[index].HasArm() && !cases[index].HasArmChecked()) {
          has_poll_case = has_poll_case ||
                          (!cases[index].is_default && cases[index].HasProbe());
          continue;
        }
        if (wait_state->IsSelected()) {
          // 内建 channel case 已经在锁内获胜；继续注册只会留下待清理的
          // 外部回调，直接跳过。
          break;
        }
        bool armed = true;
        if (cases[index].HasArmChecked()) {
          armed = cases[index].vtable->arm_checked(cases[index].ctx, wait_state, index);
        } else {
          cases[index].vtable->arm(cases[index].ctx, wait_state, index);
        }
        if (!armed && !wait_state->IsSelected()) {
          throw std::runtime_error("channel select case registration failed");
        }
      }
    } catch (...) {
      select_locks.Release();
      for (const auto* notify : disarm_notifies) {
        try {
          notify->vtable->notify_change(notify->ctx);
        } catch (...) {
          // 通知失败不能阻止回滚。
        }
      }
      disarm_notifies.clear();
      wait_state->Cancel();
      disarm(cases, wait_state);
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kInvalid, detail::ValueOperationError()};
    }

    // step4：arm 期间可能已经有 channel 就绪并选中了我们，
    // 这里立即尝试把结果取走，避免多睡一轮。
    std::size_t selected_index = SelectResult::kNoSelection;
    SelectProbe selected_probe;
    bool take_failed = false;
    const auto take_selected = [&] {
      try {
        return wait_state->Take(&selected_index, &selected_probe);
      } catch (...) {
        // 结果复制失败时不能把已选状态当作未发生，否则会继续等待并
        // 让注册节点泄漏；由调用方走统一取消/拆除路径。
        take_failed = true;
        return false;
      }
    };
    if (take_selected()) {
      disarm(cases, wait_state);
      return {selected_index, selected_probe.ready, selected_probe.ok,
              std::move(selected_probe)};
    }
    if (take_failed) {
      wait_state->Cancel();
      disarm(cases, wait_state);
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kInvalid, detail::ValueOperationError()};
    }

    // step5：注册取消回调后挂起等待。回调里只做 Notify，
    // 真正的状态判断留给被唤醒之后。
    DoneSignal::CallbackId callback_id = 0;
    if (context) {
      try {
        callback_id = context->Done().AddCallback([wait_state] {
          wait_state->Notify();
        });
      } catch (...) {
        // 回调注册可能因分配失败而抛出；此时必须先取消并拆除所有
        // channel 节点，否则下一次发送会唤醒已返回的 Select。
        wait_state->Cancel();
        disarm(cases, wait_state);
        return {SelectResult::kNoSelection, false, false, {},
                ContextChannelStatus::kInvalid, detail::ValueOperationError()};
      }
    }

    const auto remove_callback = [&] {
      if (context && callback_id != 0) {
        try {
          context->Done().RemoveCallback(callback_id);
        } catch (...) {
          // 仅清理观察者注册；等待节点拆除不能被异常打断。
        }
      }
    };

    bool custom_selected = false;
    bool channel_selected = false;
    for (;;) {
      if (take_selected()) {
        channel_selected = true;
        break;
      }
      if (take_failed) {
        break;
      }

      // 已挂起的 channel case 不能再次轮询：TryRecv/TrySend 可能消耗一次
      // 传输，却没有发布共享选择状态。
      for (std::size_t index = 0; index < cases.size(); ++index) {
        if (cases[index].is_default || cases[index].HasArm() ||
            cases[index].HasArmChecked() ||
            !cases[index].HasProbe()) {
          continue;
        }
        SelectProbe probe;
        try {
          probe = cases[index].vtable->probe(cases[index].ctx);
        } catch (...) {
          remove_callback();
          wait_state->Cancel();
          disarm(cases, wait_state);
          return {SelectResult::kNoSelection, false, false, {},
                  ContextChannelStatus::kInvalid, detail::ValueOperationError()};
        }
        try {
          if (probe.ready && wait_state->TrySelect(index, std::move(probe))) {
            custom_selected = true;
            break;
          }
        } catch (...) {
          remove_callback();
          wait_state->Cancel();
          disarm(cases, wait_state);
          return {SelectResult::kNoSelection, false, false, {},
                  ContextChannelStatus::kInvalid, detail::ValueOperationError()};
        }
      }
      if (custom_selected) {
        break;
      }
      if (context && context->IsDone()) {
        break;
      }
      if (core::ParkingCondition::CancellationRequested()) {
        break;
      }
      try {
        if (deadline.has_value()) {
          const auto now = std::chrono::steady_clock::now();
          if (now >= *deadline) {
            break;
          }
          auto remaining = *deadline - now;
          if (has_poll_case && remaining > std::chrono::milliseconds(2)) {
            remaining = std::chrono::milliseconds(2);
          }
          wait_state->WaitFor(remaining, context);
        } else if (has_poll_case) {
          wait_state->WaitFor(std::chrono::milliseconds(2), context);
        } else {
          wait_state->Wait(context);
        }
      } catch (...) {
        remove_callback();
        wait_state->Cancel();
        disarm(cases, wait_state);
        return {SelectResult::kNoSelection, false, false, {},
                ContextChannelStatus::kInvalid, detail::ValueOperationError()};
      }
    }

    remove_callback();
    if (!channel_selected && !custom_selected) {
      // ctx 已结束时，DoneCase 的 probe 可能还没机会执行（循环里 arm 过的
      // case 会被跳过）；在 Cancel 之前补一次无副作用探测，否则会把已经
      // 选中的取消分支误报成 NoSelection（审计 D1，复现率 8%~19%）。
      bool cancel_probe_selected = false;
      if (context && context->IsDone()) {
        for (std::size_t index = 0; index < cases.size(); ++index) {
          if (!cases[index].HasCancelProbe()) {
            continue;
          }
          try {
            auto probe = cases[index].vtable->cancel_probe(cases[index].ctx);
            if (probe.ready &&
                wait_state->TrySelect(index, std::move(probe))) {
              cancel_probe_selected = true;
              break;
            }
          } catch (...) {
            // 取消探测只影响回滚路径；构造失败按未选中处理。
          }
        }
      }
      if (!cancel_probe_selected) {
        // 移除等待节点前，先把超时或取消与迟到的 channel 交接线性化；如果
        // 交接已经赢得竞争，则保留交接结果。
        wait_state->Cancel();
      }
      if (take_selected()) {
        channel_selected = true;
      }
    } else if (custom_selected) {
      channel_selected = take_selected();
    }
    disarm(cases, wait_state);

    if (take_failed) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kInvalid, detail::ValueOperationError()};
    }
    if (channel_selected) {
      GO2CPP_DEBUG_EVENT(kChannelSelect, GO2CPP_DEBUG_BOUND_TASK(),
                         static_cast<std::uint64_t>(selected_index));
      return {selected_index, selected_probe.ready, selected_probe.ok,
              std::move(selected_probe)};
    }
    if (context && context->IsDone()) {
      if (auto cancelled = take_cancelled_case()) {
        return std::move(*cancelled);
      }
      const auto err = context->Err();
      const bool deadline_error = err && Is(err, DeadlineExceededError());
      return {SelectResult::kNoSelection, false, false, {},
              deadline_error ? ContextChannelStatus::kDeadlineExceeded
                             : ContextChannelStatus::kCancelled,
              err ? err : CanceledError()};
    }
    if (core::ParkingCondition::CancellationRequested()) {
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kCancelled, CanceledError()};
    }
    if (deadline.has_value() &&
        std::chrono::steady_clock::now() >= *deadline) {
      GO2CPP_DEBUG_EVENT(kChannelSelect, GO2CPP_DEBUG_BOUND_TASK(),
                         ::go2cpp::debug::kNoSelectCase);
      return {SelectResult::kNoSelection, false, false, {},
              ContextChannelStatus::kTimedOut, ChannelTimeoutError()};
    }
  }
}

}  // namespace detail

SelectResult Select(const std::vector<SelectCase>& cases,
                    const ContextPtr& context,
                    std::optional<ContextDuration> timeout) {
  return detail::SelectImpl(cases.data(), cases.size(), context, timeout);
}

}  // namespace go2cpp
