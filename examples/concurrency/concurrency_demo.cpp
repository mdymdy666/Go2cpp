/**
 * @file concurrency_demo.cpp
 * @brief concurrency 模块可运行示例（不进入库目标，也不改现有 CMake 文件）。
 *
 * 覆盖 5 条主线：
 *   1. Scheduler + Fiber + 无缓冲 Channel 的 ping-pong（park/wake 路径）；
 *   2. Channel + Select（RecvCase / AfterCase 超时分支）；
 *   3. sync::Mutex + WaitGroup + FiberLocal（受管 G 上的同步与执行体局部状态）；
 *   4. Future/Promise + Context 取消（异步结果与可取消等待）；
 *   5. FastSpscChannel 单线程快路径（固定容量数据面通道）。
 *
 * 编译运行：examples/concurrency/build_and_run.sh
 * 退出码：0 全部通过；1 有断言失败（打印 [FAIL] 行）。
 */
#include "go2cpp/channel.hpp"
#include "go2cpp/context.hpp"
#include "go2cpp/concurrency/channel_data_plane.hpp"
#include "go2cpp/fiber_local.hpp"
#include "go2cpp/future.hpp"
#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <utility>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

int g_failed = 0;

/// @brief 记录一条示例断言；失败只累加计数，不中断后续场景。
void Check(bool ok, const char* what) {
  std::printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) {
    ++g_failed;
  }
}

double Millis(Clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

// ---------------------------------------------------------------------------
// 1. Scheduler + Fiber + 无缓冲 Channel：两个 G 来回交接
// ---------------------------------------------------------------------------
void DemoPingPong() {
  std::printf("[1] Scheduler + Fiber + 无缓冲 Channel ping-pong\n");
  constexpr int kRounds = 20000;
  go2cpp::Scheduler scheduler(2);
  scheduler.start();

  auto a = go2cpp::MakeChannel<int>(0);
  auto b = go2cpp::MakeChannel<int>(0);
  const auto start = Clock::now();
  auto t1 = scheduler.spawn([a, b] {
    for (int i = 0; i < kRounds; ++i) {
      (void)a->Recv();   // 受管 G：park，让出 M
      (void)b->Send(1);
    }
  });
  auto t2 = scheduler.spawn([a, b] {
    for (int i = 0; i < kRounds; ++i) {
      (void)a->Send(1);
      (void)b->Recv();
    }
  });
  const bool done = t1 != nullptr && t2 != nullptr &&
                    t1->wait_for(10s) && t2->wait_for(10s);
  const auto elapsed = Clock::now() - start;
  Check(done, "两个 Fiber 在 10s 内完成 20000 次握手");
  if (done) {
    const double ns = static_cast<double>(
                          std::chrono::duration_cast<std::chrono::nanoseconds>(
                              elapsed)
                              .count()) /
                      static_cast<double>(kRounds * 2);
    std::printf("  elapsed=%.3f ms  ns/switch=%.1f\n", Millis(elapsed), ns);
  }
  scheduler.shutdown_for(5s);
}

// ---------------------------------------------------------------------------
// 2. Channel + Select：有值分支优先，AfterCase 提供超时分支
// ---------------------------------------------------------------------------
void DemoSelect() {
  std::printf("[2] Channel + Select（RecvCase / AfterCase）\n");
  go2cpp::Scheduler scheduler(1);
  scheduler.start();

  auto ch_int = go2cpp::MakeChannel<int>(1);
  auto ch_text = go2cpp::MakeChannel<std::string>(1);
  (void)ch_int->Send(7);
  (void)ch_text->Send(std::string("select"));

  const auto picked =
      go2cpp::Select({go2cpp::RecvCase(ch_int), go2cpp::RecvCase(ch_text)},
                     {}, 100ms);
  Check(picked.selected, "两个就绪通道中选中一个（随机起点，不固定优先级）");
  bool value_ok = false;
  if (picked.index == 0) {
    const auto value = picked.Value<int>();
    value_ok = value.has_value() && *value == 7;
  } else if (picked.index == 1) {
    const auto value = picked.Value<std::string>();
    value_ok = value.has_value() && *value == "select";
  }
  Check(value_ok, "选中分支返回了对应通道的值");

  auto empty = go2cpp::MakeChannel<int>(0);
  const auto start = Clock::now();
  const auto timed =
      go2cpp::Select({go2cpp::RecvCase(empty), go2cpp::AfterCase(30ms)},
                     {}, 500ms);
  const auto elapsed = Clock::now() - start;
  Check(timed.selected && timed.index == 1,
        "AfterCase(30ms) 成为唯一就绪分支");
  Check(elapsed >= 20ms && elapsed < 1s, "AfterCase 等待时长在 20ms..1s 之间");
  scheduler.shutdown_for(5s);
}

// ---------------------------------------------------------------------------
// 3. sync::Mutex + WaitGroup + FiberLocal：受管 G 上的互斥与执行体局部值
// ---------------------------------------------------------------------------
void DemoSyncPrimitives() {
  std::printf("[3] sync::Mutex + WaitGroup + FiberLocal\n");
  constexpr int kFibers = 4;
  constexpr int kIters = 10000;
  go2cpp::Scheduler scheduler(kFibers);
  scheduler.start();

  go2cpp::sync::Mutex mutex;
  go2cpp::sync::WaitGroup group;
  std::uint64_t total = 0;
  static go2cpp::FiberLocal<int> local;  // 按逻辑 Fiber 索引，不跟 M 走

  group.Add(kFibers);
  for (int k = 0; k < kFibers; ++k) {
    auto task = scheduler.spawn([&mutex, &group, &total, k] {
      local.GetOrCreate() = k;
      for (int i = 0; i < kIters; ++i) {
        mutex.Lock();
        ++total;
        mutex.Unlock();
      }
      const int* seen = local.TryGet();
      Check(seen != nullptr && *seen == k,
            "FiberLocal 在同一 Fiber 内保持自己的值");
      group.Done();
    });
    Check(static_cast<bool>(task), "spawn 返回非空 Task");
  }
  Check(group.WaitFor(10s), "WaitGroup 在 10s 内归零");
  Check(total == static_cast<std::uint64_t>(kFibers) * kIters,
        "Mutex 保护的计数无丢失");
  scheduler.shutdown_for(5s);
}

// ---------------------------------------------------------------------------
// 4. Future/Promise + Context：异步结果与可取消等待
// ---------------------------------------------------------------------------
void DemoFutureContext() {
  std::printf("[4] Future/Promise + Context 取消\n");
  go2cpp::Scheduler scheduler(1);
  scheduler.start();

  auto pair = go2cpp::MakePromise<int>();
  auto promise =
      std::make_shared<go2cpp::Promise<int>>(std::move(pair.first));
  auto future = std::move(pair.second);
  auto producer = scheduler.spawn([promise] { (void)promise->SetValue(42); });
  const auto result = future.GetResultFor(2s);
  Check(result.Ok() && result.Value() != nullptr && *result.Value() == 42,
        "Future::GetResultFor 拿到 42");
  Check(producer != nullptr && producer->wait_for(2s), "生产 Fiber 正常结束");

  auto cancel_pair = go2cpp::WithCancel(go2cpp::Background());
  auto channel = go2cpp::MakeChannel<int>(0);
  auto waiter = scheduler.spawn([channel, ctx = cancel_pair.first] {
    const auto recv = channel->RecvFor(500ms, ctx);
    Check(recv.status == go2cpp::ContextChannelStatus::kCancelled,
          "Context 取消唤醒 RecvFor（kCancelled）");
  });
  std::this_thread::sleep_for(20ms);  // 主线程是边界线程：这里只用来错开取消时机
  cancel_pair.second();
  Check(waiter != nullptr && waiter->wait_for(2s), "等待 Fiber 被取消后返回");
  scheduler.shutdown_for(5s);
}

// ---------------------------------------------------------------------------
// 5. FastSpscChannel：单线程快路径，固定容量、FIFO、无丢失
// ---------------------------------------------------------------------------
void DemoChannelDataPlane() {
  std::printf("[5] FastSpscChannel 单线程 TrySend/TryRecv\n");
  go2cpp::FastSpscChannel<std::uint64_t, 64> channel;
  constexpr int kIters = 1000;
  bool ok = true;
  for (int i = 0; i < kIters; ++i) {
    ok = ok && channel.TrySend(static_cast<std::uint64_t>(i)) ==
                   go2cpp::FastStatus::kOk;
    std::uint64_t value = 0;
    ok = ok && channel.TryRecv(value) == go2cpp::FastStatus::kOk &&
         value == static_cast<std::uint64_t>(i);
  }
  Check(ok, "1000 次 TrySend/TryRecv 顺序与值都正确");
  channel.Close();
  Check(channel.IsClosed(), "Close 后 IsClosed() 为 true");
}

}  // namespace

int main() {
  DemoPingPong();
  DemoSelect();
  DemoSyncPrimitives();
  DemoFutureContext();
  DemoChannelDataPlane();

  if (g_failed == 0) {
    std::printf("\nconcurrency demo: ALL PASS\n");
    return 0;
  }
  std::printf("\nconcurrency demo: %d FAILURE(S)\n", g_failed);
  return 1;
}
