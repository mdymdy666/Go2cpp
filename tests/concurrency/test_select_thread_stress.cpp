/**
 * @file test_select_thread_stress.cpp
 * @brief 线程级 `Select` 并发压测（**不启动 Scheduler / Fiber**）。
 *
 * 用途：
 *  1. P1-② 回归：`Select` 的 arm -> 等待 -> disarm 与对端 `Send/Close`
 *     并发竞争时，disarm 必须 noexcept、不得残留等待节点（残留节点会在
 *     后续 Wake 中变成 UAF）；本文件在 TSan/ASan 下反复触发该窗口。
 *  2. P1-③ 门禁：作为 `tests/concurrency/run_tsan.sh` 的 Select 覆盖面
 *     （test_channel 是聚合 TU，无法单独插桩执行）。
 *
 * 与 Fiber 无关：全部用 std::thread + ContextChannel，避免自定义栈在
 * TSan 下产生 shadow stack 假阳性。
 *
 * 运行：
 *   tests/concurrency/run_tsan.sh                  # TSan（0 report 门禁）
 *   TSAN_BUILD_DIR=... tests/concurrency/run_tsan.sh
 * 直接运行（无 sanitizer）也可作为普通并发回归：
 *   ./test_select_thread_stress
 */

#include "go2cpp/channel.hpp"
#include "go2cpp/concurrency/select.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

/// @brief 记录一次断言；失败时打印 file:line，便于门禁日志定位。
void Check(bool ok, const char* expr, const char* file, int line) {
  const int check = g_checks.fetch_add(1) + 1;
  if (ok) {
    return;
  }
  const int failures = g_failures.fetch_add(1) + 1;
  std::fprintf(stderr, "[FAIL] %s:%d: %s (check #%d, failures=%d)\n", file,
               line, expr, check, failures);
  std::fflush(stderr);
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)

// P1-②：disarm 必须是 noexcept —— 公共 DisarmSelect 与 Select 内部使用的
// DisarmSelectLocked 都不允许把异常抛到「已返回 Select 的节点清理」路径上。
static_assert(
    noexcept(std::declval<go2cpp::ContextChannel<int>&>().DisarmSelect(
        std::declval<const std::shared_ptr<go2cpp::detail::SelectWaitState>&>())),
    "ContextChannel::DisarmSelect must be noexcept");
static_assert(
    noexcept(std::declval<go2cpp::ContextChannel<int>&>().DisarmSelectLocked(
        std::declval<const std::shared_ptr<go2cpp::detail::SelectWaitState>&>())),
    "ContextChannel::DisarmSelectLocked must be noexcept");

/// @brief 场景 1：Select 接收者与并发 Send/Close 竞争。
///
/// 每轮：一个 Select 线程反复接收，一个发送线程反复发送，另一个线程在
/// 中途 Close；Select 的 arm/disarm 与 Close 的 Wake 必然交错。旧代码若
/// disarm 抛异常（锁集分配）会留下指向已返回 Select 的节点，后续 Wake
/// 即访问悬垂状态；TSan/ASan 会在此场景暴露。
void TestSelectRecvVsSendAndClose() {
  constexpr int kRounds = 300;
  for (int round = 0; round < kRounds; ++round) {
    auto channel = go2cpp::MakeChannel<int>(0);
    std::atomic<bool> start{false};
    std::atomic<int> received{0};
    std::atomic<int> closed{0};
    std::atomic<int> sent{0};

    std::thread select_thread([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int i = 0; i < 64; ++i) {
        const auto result = go2cpp::Select(
            {go2cpp::RecvCase(channel)}, {},
            std::optional<go2cpp::ContextDuration>(5ms));
        if (result.status == go2cpp::ContextChannelStatus::kReady) {
          received.fetch_add(1, std::memory_order_relaxed);
        } else if (result.status == go2cpp::ContextChannelStatus::kClosed) {
          closed.fetch_add(1, std::memory_order_relaxed);
          break;
        }
      }
    });
    std::thread send_thread([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int i = 0; i < 64; ++i) {
        const auto result = channel->SendFor(i, 2ms);
        if (result.status == go2cpp::ContextChannelStatus::kReady) {
          sent.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        break;
      }
    });
    std::thread close_thread([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      std::this_thread::sleep_for(1ms);
      channel->Close();
    });

    start.store(true, std::memory_order_release);
    select_thread.join();
    send_thread.join();
    close_thread.join();
    CHECK(received.load() + closed.load() > 0);
    CHECK(sent.load() <= 64);
  }
}

/// @brief 场景 2：超时 Select（arm -> 超时 -> disarm）与发送者高频竞争。
///
/// 这是 disarm 与「迟到的 channel 交接」之间最窄的窗口：发送者可能刚
/// 摘到等待节点、Select 同时超时 disarm。多次循环放大该窗口。
void TestSelectTimeoutVsSender() {
  constexpr int kSelectors = 2;
  constexpr int kSenders = 2;
  constexpr int kIterations = 200;
  for (int round = 0; round < 20; ++round) {
    auto channel = go2cpp::MakeChannel<int>(0);
    std::atomic<bool> start{false};
    std::atomic<int> timeouts{0};
    std::atomic<int> received{0};
    std::atomic<int> sent{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < kSelectors; ++t) {
      threads.emplace_back([&] {
        while (!start.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        for (int i = 0; i < kIterations; ++i) {
          const auto result = go2cpp::Select(
              {go2cpp::RecvCase(channel)}, {},
              std::optional<go2cpp::ContextDuration>(200us));
          if (result.status == go2cpp::ContextChannelStatus::kTimedOut ||
              result.status == go2cpp::ContextChannelStatus::kCancelled) {
            timeouts.fetch_add(1, std::memory_order_relaxed);
          } else if (result.status == go2cpp::ContextChannelStatus::kReady) {
            received.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
    }
    for (int t = 0; t < kSenders; ++t) {
      threads.emplace_back([&] {
        while (!start.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        for (int i = 0; i < kIterations; ++i) {
          const auto result = channel->SendFor(i, 300us);
          if (result.status == go2cpp::ContextChannelStatus::kReady) {
            sent.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
    }

    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
      thread.join();
    }
    CHECK(timeouts.load() + received.load() > 0);
    CHECK(received.load() <= sent.load() + kSelectors);
  }
}

/// @brief 场景 3：同一 Select 同时挂两个通道（多锁 disarm）。
///
/// `SelectLockSet` 会按地址排序后一次性持有两个通道的锁；这里让一个通道
/// 的发送者与另一个通道的 Close 并发，覆盖「多把锁的 arm/disarm」路径。
void TestSelectMultiChannelDisarm() {
  constexpr int kRounds = 200;
  for (int round = 0; round < kRounds; ++round) {
    auto first = go2cpp::MakeChannel<int>(0);
    auto second = go2cpp::MakeChannel<int>(0);
    std::atomic<bool> start{false};
    std::atomic<int> selected{0};

    std::thread selector([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int i = 0; i < 32; ++i) {
        const auto result = go2cpp::Select(
            {go2cpp::RecvCase(first), go2cpp::RecvCase(second)}, {},
            std::optional<go2cpp::ContextDuration>(1ms));
        if (result.status == go2cpp::ContextChannelStatus::kReady ||
            result.status == go2cpp::ContextChannelStatus::kClosed) {
          selected.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
    std::thread first_sender([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int i = 0; i < 32; ++i) {
        (void)first->SendFor(i, 1ms);
      }
    });
    std::thread second_closer([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      std::this_thread::sleep_for(1ms);
      second->Close();
    });

    start.store(true, std::memory_order_release);
    selector.join();
    first_sender.join();
    second_closer.join();
    CHECK(selected.load() > 0);
  }
}

}  // namespace

int main() {
  std::printf("=== Go2Cpp Select thread stress（TSan/ASan 用）===\n");
  std::fflush(stdout);

  // 门禁看门狗：任一场景死锁时以非零退出，避免 CI/TSan 脚本无限挂起。
  std::atomic<bool> done{false};
  std::thread watchdog([&done] {
    for (int i = 0; i < 240; ++i) {  // 120 秒
      std::this_thread::sleep_for(500ms);
      if (done.load(std::memory_order_acquire)) {
        return;
      }
    }
    std::fprintf(stderr, "[watchdog] select thread stress timed out\n");
    std::fflush(stderr);
    std::_Exit(3);
  });
  watchdog.detach();

  TestSelectRecvVsSendAndClose();
  TestSelectTimeoutVsSender();
  TestSelectMultiChannelDisarm();

  done.store(true, std::memory_order_release);
  std::printf("[select-thread-stress] checks=%d failures=%d\n",
              g_checks.load(), g_failures.load());
  if (g_failures.load() != 0) {
    std::fprintf(stderr, "[select-thread-stress] failures=%d\n",
                 g_failures.load());
    return 1;
  }
  std::printf("[select-thread-stress] all checks passed\n");
  return 0;
}
