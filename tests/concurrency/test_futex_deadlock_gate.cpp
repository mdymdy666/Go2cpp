/**
 * @file test_futex_deadlock_gate.cpp
 * @brief 死锁门禁：Channel 等待原语的「不丢唤醒 / 单播 / 单线程 Fiber 交接」。
 *
 * ## 为什么需要这个测试
 *
 * 非 Linux 的旧实现用「全局 `std::mutex` + `condition_variable`」替代 futex，
 * 与 futex **不等价**，缺陷可以在不依赖时序运气的情况下被观测到：
 *
 * 1. **广播 vs 单播**：旧实现没有 per-address 关联，唤醒只能 `notify_all`，
 *    唤醒 word1 会惊起在 word2 上睡着的线程；futex `FUTEX_WAKE(1)` /
 *    `WakeByAddressSingle` 是 per-address 的。
 *    → `RunWakeGranularityGate`（断言「唤醒 w1 时 w2 的等待者必须等满超时」）
 * 2. **丢唤醒窗口**：唤醒可落在「检查完 word」与「cv.wait 真正入队」之间，
 *    无超时的等待会永久挂起。→ `RunNoLostWakeupGate`（无超时等待 + 立即
 *    唤醒，丢一次就永久挂起，由 1s 看门狗判失败）
 * 3. **所有权语义 vs 无所有权**：`std::mutex` 有 owner，Fiber 持锁 park 后
 *    同一条 OS 线程上的另一个 Fiber 会被阻塞；futex/WaitOnAddress 没有所有权。
 *    → `RunSingleOsThreadFiberGate`（单 OS 线程 + 两个 Fiber 的 channel 交接）
 *
 * ## 门禁
 *
 * 整个测试有 **1000ms** 看门狗：任一子用例永久挂起，进程以 2 退出并打印
 * 「丢唤醒/死锁」。因此「死锁」表现为**测试失败**，而不是 CI 卡死。
 *
 * ## 运行
 *
 * 本文件不进 CMake（任务约束只允许新增测试文件、不改 CMakeLists），
 * 用下面命令独立编译运行（见交付报告）：
 * ```
 * g++ -std=c++17 -O2 -I include tests/concurrency/test_futex_deadlock_gate.cpp \
 *     -o .build-futex/test_futex_deadlock_gate \
 *     -L .build-futex -Wl,-rpath,$PWD/.build-futex \
 *     -lgo2cpp_channel -lgo2cpp_scheduler -lgo2cpp_fiber -lpthread -ldl
 * ```
 */
#include "go2cpp/channel.hpp"
#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

std::atomic<bool> g_finished{false};
std::atomic<int> g_failures{0};

/// @brief 记录一次失败（不立即退出，便于一次跑出全部结论）。
void Fail(const char* what) {
  std::fprintf(stderr, "[deadlock-gate] FAIL: %s\n", what);
  std::fflush(stderr);
  g_failures.fetch_add(1, std::memory_order_relaxed);
}

/**
 * @brief 启动看门狗：超过 budget 仍未完成就以 2 退出。
 * @param budget [in] 整个测试的时间上限（含所有子用例）。
 * @note 线程 detach：主流程正常结束时 `g_finished` 置位，它最多再睡 2ms。
 *       超时用 `std::_Exit` 而不是 `return`——此时必然有线程永久阻塞，
 *       正常退出会卡在 join/静态析构上。
 */
void StartWatchdog(std::chrono::milliseconds budget) {
  std::thread([budget] {
    const auto deadline = Clock::now() + budget;
    while (!g_finished.load(std::memory_order_acquire)) {
      if (Clock::now() >= deadline) {
        std::fprintf(stderr,
                     "[deadlock-gate] FAIL: 超过 %lld ms 未完成（丢唤醒/死锁）\n",
                     static_cast<long long>(budget.count()));
        std::fflush(stderr);
        std::_Exit(2);
      }
      std::this_thread::sleep_for(2ms);
    }
  }).detach();
}

/**
 * @brief 无超时等待 + 立即唤醒：丢唤醒会永久挂起。
 *
 * 每轮：新开一个线程对**自己的**等待字做 `ChannelFutexWait(word, 0, nullopt)`
 * （无超时 → 走 `INFINITE`），主线程看到它「即将 park」后立刻 `fetch_add` +
 * `ChannelFutexWake`。唤醒刻意压在最坏的时序上（尽可能早），覆盖
 * 「比较已完成、尚未入队」的窗口：
 * - futex / WaitOnAddress：由内核按地址比较+记账兜底，不丢；
 * - 旧 std::mutex+cv：notify 可落在 `cv.wait` 入队之前，丢唤醒 → 永久挂起。
 *
 * @return 无；失败写 `g_failures`，挂起由看门狗判失败。
 */
void RunNoLostWakeupGate() {
  constexpr int kRounds = 2000;
  const auto started = Clock::now();
  for (int round = 0; round < kRounds; ++round) {
    std::atomic<std::uint32_t> word{0};
    std::atomic<int> stage{0};
    std::thread waiter([&word, &stage] {
      stage.store(1, std::memory_order_release);
      // 无超时：一旦丢唤醒就是永久挂起，没有任何「超时后自愈」的退路。
      go2cpp::detail::ChannelFutexWait(&word, 0, std::nullopt);
      stage.store(2, std::memory_order_release);
    });
    while (stage.load(std::memory_order_acquire) != 1) {
      std::this_thread::yield();
    }
    // 唤醒尽可能早：压在「比较完成、尚未入队」的窗口上。
    word.fetch_add(1, std::memory_order_release);
    go2cpp::detail::ChannelFutexWake(&word);
    waiter.join();
    if (stage.load(std::memory_order_acquire) != 2) {
      Fail("等待者在被唤醒后没有返回");
      return;
    }
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           Clock::now() - started)
                           .count();
  std::printf("[deadlock-gate] no-lost-wakeup: %d 轮通过（%lld ms）\n",
              kRounds, static_cast<long long>(elapsed));
}

/**
 * @brief 唤醒粒度：唤醒 w1 不得惊动在 w2 上等待的线程。
 *
 * 两个等待者各自带 150ms 超时。主线程等两者就绪并再等 30ms（确保真的入队）
 * 后只唤醒 w1：
 * - 正确实现（per-address 单播）：w1 立刻返回，w2 等满约 150ms；
 * - 旧实现（全局 cv + notify_all）：w2 在约 30ms 时被惊起并立即返回 →
 *   下面的 `elapsed2 >= 120ms` 断言失败。
 *
 * @return 无；失败写 `g_failures`。
 */
void RunWakeGranularityGate() {
  std::atomic<std::uint32_t> word1{0};
  std::atomic<std::uint32_t> word2{0};
  std::atomic<int> ready{0};
  std::chrono::nanoseconds elapsed1{0};
  std::chrono::nanoseconds elapsed2{0};

  const auto wait_with_timeout = [](std::atomic<std::uint32_t>* word,
                                    std::chrono::nanoseconds* elapsed,
                                    std::atomic<int>* ready_flag) {
    ready_flag->fetch_add(1, std::memory_order_release);
    const auto start = Clock::now();
    go2cpp::detail::ChannelFutexWait(word, 0, start + 150ms);
    *elapsed = Clock::now() - start;
  };

  std::thread waiter1(wait_with_timeout, &word1, &elapsed1, &ready);
  std::thread waiter2(wait_with_timeout, &word2, &elapsed2, &ready);
  while (ready.load(std::memory_order_acquire) != 2) {
    std::this_thread::yield();
  }
  // 给两者时间真正进入内核等待（长于一次 park 的入队开销，远小于 150ms）。
  std::this_thread::sleep_for(30ms);
  word1.fetch_add(1, std::memory_order_release);
  go2cpp::detail::ChannelFutexWake(&word1);
  waiter1.join();
  waiter2.join();

  const auto ms1 =
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed1).count();
  const auto ms2 =
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed2).count();
  std::printf("[deadlock-gate] wake-granularity: w1=%lldms w2=%lldms\n",
              static_cast<long long>(ms1), static_cast<long long>(ms2));
  if (ms1 >= 120) {
    Fail("被唤醒的等待者（w1）没有及时返回");
  }
  if (ms2 < 120) {
    Fail("唤醒 w1 惊动了在 w2 上等待的线程（futex 应为 per-address 单播）");
  }
}

/**
 * @brief 单 OS 线程上两个 Fiber 的 channel 交接（不阻塞线程）。
 *
 * 配置成 1 个 P / 1 个 worker = 一条 OS 线程；接收方 Fiber 在无缓冲 channel
 * 上阻塞，发送方 Fiber 在同一线程上发送。断言接收方 800ms 内恢复且拿到 42。
 *
 * @note 生产路径上受管 Fiber 走 `Scheduler::park_wait`（不经过 futex 原语），
 *       本用例守的是「channel 在单线程上不会卡死」这一层；直接验证原语
 *       语义的是前两个用例。这一点在交付报告里如实说明。
 */
void RunSingleOsThreadFiberGate() {
  go2cpp::SchedulerConfig config;
  config.processor_count = 1;
  config.min_workers = 1;
  config.max_workers = 1;
  go2cpp::Scheduler scheduler(config);
  scheduler.start();

  auto channel = go2cpp::MakeChannel<int>(0);
  std::atomic<int> received{0};
  auto receiver = scheduler.spawn([&channel, &received] {
    auto result = channel->Recv();
    if (result.Ok()) {
      received.store(result.ValueOrDefault(), std::memory_order_release);
    }
  });
  auto sender = scheduler.spawn([&channel] { (void)channel->Send(42); });

  const bool done = receiver->wait_for(800ms);
  if (!done) {
    Fail("单 OS 线程上的 Fiber 接收方在 800ms 内没有恢复（channel 交接卡住）");
  }
  if (received.load(std::memory_order_acquire) != 42) {
    Fail("Fiber 收到的值不是 42");
  }
  (void)sender->wait_for(800ms);
  (void)scheduler.shutdown_for(5s);
  std::printf("[deadlock-gate] single-os-thread-fiber: done=%d value=%d\n",
              done ? 1 : 0, received.load(std::memory_order_acquire));
}

}  // namespace

/**
 * @brief 依次跑三个门禁用例；任一致命挂起由看门狗以超时兜底。
 * @return 0 全部通过；1 有断言失败；2 看门狗判定死锁。
 */
int main() {
  std::printf("[deadlock-gate] 开始（看门狗 1000ms）\n");
  std::fflush(stdout);
  StartWatchdog(1000ms);

  RunNoLostWakeupGate();
  RunWakeGranularityGate();
  RunSingleOsThreadFiberGate();

  g_finished.store(true, std::memory_order_release);
  const int failures = g_failures.load(std::memory_order_relaxed);
  if (failures != 0) {
    std::printf("[deadlock-gate] FAILED: %d 处断言失败\n", failures);
    return 1;
  }
  std::printf("[deadlock-gate] PASS\n");
  return 0;
}
