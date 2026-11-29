/**
 * @file test_fiber_channel.cpp
 * @brief `FiberChannel<T, Cap>` 的功能、Fiber 阻塞、Select 复用、跨线程
 *        误用中止、随机对拍与 5 个真实场景测试（独立可执行）。
 *
 * 覆盖矩阵：
 *  1. 契约：`is_channel_like`、EBO、零虚函数（编译期静态断言）；
 *  2. cap0/cap1/cap64 的 Try 快路径：满/空、FIFO、close 排空、幂等 close；
 *  3. Fiber 阻塞：cap0 rendezvous 与 cap64 缓冲的 Send/Recv、Close 唤醒
 *     阻塞的接收者/发送者；
 *  4. Select：多路就绪、DefaultCase、空通道无 default（kNoScheduler）、与
 *     `Channel` 共用同一个 `Select`、直接 arm/disarm 协议；
 *  5. 误用：跨线程调用必须 abort（fork 子进程验证 SIGABRT）；
 *  6. 随机：单线程 20 万步与 std::deque 模型对拍；
 *  7. 5 个真实场景：流水线、请求-响应、日志汇聚、关闭排空、背压。
 *
 * 编译（CMake target `go2cpp_fiber_channel_test`）：
 *   ninja -C .build-p204 go2cpp_fiber_channel_test
 * 运行：
 *   .build-p204/go2cpp_fiber_channel_test
 */

#include "go2cpp/concurrency/fiber_channel.hpp"
#include "go2cpp/scheduler.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using go2cpp::ContextChannelStatus;
using go2cpp::FiberChannel;
using go2cpp::FastStatus;
using go2cpp::Scheduler;
using go2cpp::SchedulerConfig;
using go2cpp::SelectProbe;
using go2cpp::SelectResult;

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

/// @brief 记录一次断言；失败时打印 file:line 与表达式。
void Check(bool ok, const char* expr, const char* file, int line) {
  g_checks.fetch_add(1, std::memory_order_relaxed);
  if (!ok) {
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "[FAIL] %s:%d: %s\n", file, line, expr);
    std::fflush(stderr);
  }
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)

/// @brief 构造 1P/1M 的 Scheduler：所有 Fiber 固定在同一 worker 线程，
///        正好满足 FiberChannel 的同线程约束。
SchedulerConfig SingleWorkerConfig() {
  SchedulerConfig config;
  config.processor_count = 1;
  config.max_workers = 1;
  config.min_workers = 1;
  config.idle_wait = 1ms;
  return config;
}

/// @brief 在独立 Scheduler 上跑一个 Fiber，返回任务是否在超时内完成。
template <typename Function>
bool RunInFiber(Function function) {
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto task = scheduler.spawn(std::move(function));
  const bool ok = task->wait_for(60s);
  scheduler.shutdown();
  CHECK(ok);
  return ok;
}

/// @brief 在独立 Scheduler 上并发跑两个 Fiber，全部完成才算通过。
template <typename First, typename Second>
bool RunFiberPair(First first, Second second) {
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto a = scheduler.spawn(std::move(first));
  auto b = scheduler.spawn(std::move(second));
  const bool ok = a->wait_for(60s) && b->wait_for(60s);
  scheduler.shutdown();
  CHECK(ok);
  return ok;
}

// ---- 编译期契约 -----------------------------------------------------------

static_assert(go2cpp::has_send<FiberChannel<int, 0>, int>::value,
              "FiberChannel must provide Send(T)");
static_assert(go2cpp::has_try_send<FiberChannel<int, 0>, int>::value,
              "FiberChannel must provide TrySend(T)");
static_assert(go2cpp::has_recv<FiberChannel<int, 0>, int>::value,
              "FiberChannel must provide Recv(T&)");
static_assert(go2cpp::has_try_recv<FiberChannel<int, 0>, int>::value,
              "FiberChannel must provide TryRecv(T&)");
static_assert(go2cpp::has_close<FiberChannel<int, 0>>::value,
              "FiberChannel must provide Close()");
static_assert(go2cpp::is_channel_like<FiberChannel<int, 0>, int>::value,
              "FiberChannel<int, 0> must satisfy the channel contract");
static_assert(go2cpp::is_channel_like<FiberChannel<int, 1>, int>::value,
              "FiberChannel<int, 1> must satisfy the channel contract");
static_assert(go2cpp::is_channel_like<FiberChannel<int, 64>, int>::value,
              "FiberChannel<int, 64> must satisfy the channel contract");
static_assert(go2cpp::is_channel_like<FiberChannel<std::string, 8>, std::string>::value,
              "FiberChannel must support non-trivial value types");
static_assert(
    std::is_empty<
        go2cpp::ChannelBase<FiberChannel<int, 0>, int>>::value,
    "ChannelBase must stay an empty base (EBO) for FiberChannel");
static_assert(!std::is_polymorphic<FiberChannel<int, 0>>::value,
              "FiberChannel must not use virtual functions");
static_assert(!std::is_polymorphic<FiberChannel<int, 64>>::value,
              "FiberChannel must not use virtual functions");

// ---- 1. Try 快路径 --------------------------------------------------------

/// @brief cap64 的入环/出环/FIFO/满/关闭排空语义。
void TestTryFastPathCap64() {
  FiberChannel<int, 64> channel;
  CHECK(channel.Capacity() == 64);
  CHECK(channel.Len() == 0);
  CHECK(!channel.IsClosed());
  for (int i = 0; i < 64; ++i) {
    CHECK(channel.TrySend(i) == FastStatus::kOk);
  }
  CHECK(channel.Len() == 64);
  CHECK(channel.TrySend(64) == FastStatus::kWouldBlock);
  CHECK(channel.Len() == 64);
  for (int i = 0; i < 64; ++i) {
    int value = -1;
    CHECK(channel.TryRecv(value) == FastStatus::kOk);
    CHECK(value == i);
  }
  CHECK(channel.Len() == 0);
  int value = -1;
  CHECK(channel.TryRecv(value) == FastStatus::kWouldBlock);
  CHECK(value == -1);
  CHECK(channel.TrySend(1) == FastStatus::kOk);
  CHECK(channel.TrySend(2) == FastStatus::kOk);
  channel.Close();
  CHECK(channel.IsClosed());
  channel.Close();  // 幂等
  CHECK(channel.TrySend(3) == FastStatus::kClosed);
  CHECK(channel.TryRecv(value) == FastStatus::kOk);  // 先排空
  CHECK(value == 1);
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value == 2);
  CHECK(channel.TryRecv(value) == FastStatus::kClosed);
  CHECK(value == 0);
}

/// @brief cap1 单槽边界（避免环在容量 1 上的别名歧义）。
void TestTryFastPathCap1() {
  FiberChannel<int, 1> channel;
  CHECK(channel.TrySend(7) == FastStatus::kOk);
  CHECK(channel.TrySend(8) == FastStatus::kWouldBlock);
  int value = 0;
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value == 7);
  CHECK(channel.TryRecv(value) == FastStatus::kWouldBlock);
  CHECK(channel.TrySend(9) == FastStatus::kOk);
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value == 9);
}

/// @brief cap0 无缓冲：无接收者时 TrySend 直接 wouldblock，反之亦然。
void TestTryFastPathCap0() {
  FiberChannel<int, 0> channel;
  CHECK(channel.Capacity() == 0);
  CHECK(channel.Len() == 0);
  int value = -1;
  CHECK(channel.TrySend(1) == FastStatus::kWouldBlock);
  CHECK(channel.TryRecv(value) == FastStatus::kWouldBlock);
  CHECK(value == -1);
  channel.Close();
  CHECK(channel.TrySend(1) == FastStatus::kClosed);
  CHECK(channel.TryRecv(value) == FastStatus::kClosed);
  CHECK(value == 0);
}

/// @brief 非平凡元素：std::string 往返与析构回收。
void TestStringPayload() {
  FiberChannel<std::string, 4> channel;
  CHECK(channel.TrySend(std::string(200, 'x')) == FastStatus::kOk);
  CHECK(channel.TrySend("hello") == FastStatus::kOk);
  std::string value;
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value.size() == 200);
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value == "hello");
}

/// @brief 通道析构必须回收环内剩余元素。
struct Tracked {
  static std::atomic<int> alive;
  int value{0};
  Tracked() noexcept { alive.fetch_add(1, std::memory_order_relaxed); }
  explicit Tracked(int input) noexcept : value(input) {
    alive.fetch_add(1, std::memory_order_relaxed);
  }
  Tracked(const Tracked& other) noexcept : value(other.value) {
    alive.fetch_add(1, std::memory_order_relaxed);
  }
  Tracked(Tracked&& other) noexcept : value(other.value) {
    alive.fetch_add(1, std::memory_order_relaxed);
  }
  Tracked& operator=(const Tracked& other) noexcept {
    value = other.value;
    return *this;
  }
  Tracked& operator=(Tracked&& other) noexcept {
    value = other.value;
    return *this;
  }
  ~Tracked() noexcept { alive.fetch_sub(1, std::memory_order_relaxed); }
};
std::atomic<int> Tracked::alive{0};

void TestDestructorReclaimsElements() {
  const int before = Tracked::alive.load(std::memory_order_relaxed);
  {
    FiberChannel<Tracked, 8> channel;
    for (int i = 0; i < 3; ++i) {
      CHECK(channel.TrySend(Tracked(i)) == FastStatus::kOk);
    }
    CHECK(channel.Len() == 3);
  }
  CHECK(Tracked::alive.load(std::memory_order_relaxed) == before);
}

// ---- 2. Fiber 阻塞 --------------------------------------------------------

/// @brief cap0 两个 Fiber 的 rendezvous 收发，校验 FIFO 与完整送达。
void TestFiberPairCap0() {
  auto channel = std::make_shared<FiberChannel<int, 0>>();
  constexpr int kTotal = 2000;
  RunFiberPair(
      [channel] {
        for (int i = 0; i < kTotal; ++i) {
          CHECK(channel->Send(i) == FastStatus::kOk);
        }
      },
      [channel] {
        for (int i = 0; i < kTotal; ++i) {
          int value = -1;
          CHECK(channel->Recv(value) == FastStatus::kOk);
          CHECK(value == i);
        }
      });
}

/// @brief cap64 两个 Fiber 的缓冲收发（生产快于消费，覆盖 park 路径）。
void TestFiberPairCap64() {
  auto channel = std::make_shared<FiberChannel<int, 64>>();
  constexpr int kTotal = 5000;
  RunFiberPair(
      [channel] {
        for (int i = 0; i < kTotal; ++i) {
          CHECK(channel->Send(i) == FastStatus::kOk);
        }
      },
      [channel] {
        for (int i = 0; i < kTotal; ++i) {
          int value = -1;
          CHECK(channel->Recv(value) == FastStatus::kOk);
          CHECK(value == i);
        }
      });
}

/// @brief 回归：capN 唤醒普通接收者时必须先写 out 再 Wake（唤醒即交付）。
///        修复前这里会拿到未写入的 -1，并在后续值上整体偏移 1。
void TestCap64WakeDeliversOut() {
  auto channel = std::make_shared<FiberChannel<int, 64>>();
  auto first = std::make_shared<std::atomic<int>>(-1);
  auto second = std::make_shared<std::atomic<int>>(-1);
  RunFiberPair(
      [channel, first, second] {
        int value = -1;
        CHECK(channel->Recv(value) == FastStatus::kOk);
        first->store(value);
        value = -1;
        CHECK(channel->Recv(value) == FastStatus::kOk);
        second->store(value);
      },
      [channel] {
        std::this_thread::sleep_for(5ms);
        CHECK(channel->TrySend(7) == FastStatus::kOk);
        std::this_thread::sleep_for(5ms);
        CHECK(channel->TrySend(8) == FastStatus::kOk);
      });
  CHECK(first->load() == 7);
  CHECK(second->load() == 8);
}

/// @brief Close 必须唤醒阻塞中的接收者，并写零值。
void TestCloseWakesBlockedReceiver() {
  auto channel = std::make_shared<FiberChannel<int, 4>>();
  RunFiberPair(
      [channel] {
        int value = -1;
        CHECK(channel->Recv(value) == FastStatus::kClosed);
        CHECK(value == 0);
      },
      [channel] {
        std::this_thread::sleep_for(5ms);
        channel->Close();
      });
}

/// @brief Close 必须唤醒阻塞中的 cap0 发送者。
void TestCloseWakesBlockedSender() {
  auto channel = std::make_shared<FiberChannel<int, 0>>();
  RunFiberPair(
      [channel] {
        CHECK(channel->Send(7) == FastStatus::kClosed);
      },
      [channel] {
        std::this_thread::sleep_for(5ms);
        channel->Close();
      });
}

// ---- 3. Select 复用 -------------------------------------------------------

/// @brief 两个 Frame 通道都有值：Select 必须选中其中一个并取走对应值。
void TestSelectMultipleReady() {
  auto first = std::make_shared<FiberChannel<int, 8>>();
  auto second = std::make_shared<FiberChannel<int, 8>>();
  RunInFiber([first, second] {
    CHECK(first->TrySend(11) == FastStatus::kOk);
    CHECK(second->TrySend(22) == FastStatus::kOk);
    const SelectResult result =
        go2cpp::Select({go2cpp::RecvCase(first), go2cpp::RecvCase(second)});
    CHECK(result.selected);
    CHECK(result.index == 0 || result.index == 1);
    const auto value = result.Value<int>();
    CHECK(value.has_value());
    if (value.has_value()) {
      CHECK((result.index == 0 && *value == 11) ||
            (result.index == 1 && *value == 22));
    }
    // 另一个通道的值仍在（probe 只会取走命中分支的值）。
    CHECK(first->Len() + second->Len() == 1);
  });
}

/// @brief 空通道 + DefaultCase：必须立即返回 default。
void TestSelectDefaultOnEmpty() {
  auto channel = std::make_shared<FiberChannel<int, 8>>();
  RunInFiber([channel] {
    const SelectResult result =
        go2cpp::Select({go2cpp::RecvCase(channel), go2cpp::DefaultCase()});
    CHECK(result.selected);
    CHECK(result.index == 1);
  });
}

/// @brief Fiber 内 Select 在空通道上等待，另一个 Fiber 的 Send 完成它。
///        这条用例覆盖 arm 登记 -> 对端 TrySelect -> 唤醒 Select 的完整路径。
void TestSelectWaitsForFiberSend() {
  auto channel = std::make_shared<FiberChannel<int, 0>>();
  auto index = std::make_shared<std::atomic<int>>(-1);
  auto value = std::make_shared<std::atomic<int>>(0);
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto waiter = scheduler.spawn([channel, index, value] {
    const SelectResult result = go2cpp::Select(
        {go2cpp::RecvCase(channel)}, {},
        std::optional<go2cpp::ContextDuration>(3s));
    index->store(static_cast<int>(result.index));
    if (const auto selected_value = result.Value<int>()) {
      value->store(*selected_value);
    }
  });
  auto sender = scheduler.spawn([channel] {
    std::this_thread::sleep_for(20ms);
    CHECK(channel->Send(123) == FastStatus::kOk);
  });
  CHECK(waiter->wait_for(10s));
  CHECK(sender->wait_for(10s));
  scheduler.shutdown();
  CHECK(index->load() == 0);
  CHECK(value->load() == 123);
}

/// @brief Fiber 内 Select 的发送分支等待另一个 Fiber 的 Recv。
void TestSelectSendWaits() {
  auto channel = std::make_shared<FiberChannel<int, 0>>();
  auto index = std::make_shared<std::atomic<int>>(-1);
  auto received = std::make_shared<std::atomic<int>>(0);
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto waiter = scheduler.spawn([channel, index] {
    const SelectResult result = go2cpp::Select(
        {go2cpp::SendCase(channel, 55)}, {},
        std::optional<go2cpp::ContextDuration>(3s));
    index->store(static_cast<int>(result.index));
  });
  auto receiver = scheduler.spawn([channel, received] {
    std::this_thread::sleep_for(20ms);
    int value = 0;
    CHECK(channel->Recv(value) == FastStatus::kOk);
    received->store(value);
  });
  CHECK(waiter->wait_for(10s));
  CHECK(receiver->wait_for(10s));
  scheduler.shutdown();
  CHECK(index->load() == 0);
  CHECK(received->load() == 55);
}

/// @brief 空通道 + 超时：Select 超时返回 kTimedOut，并摘除已登记的节点。
void TestSelectTimeout() {
  auto channel = std::make_shared<FiberChannel<int, 0>>();
  RunInFiber([channel] {
    const SelectResult result = go2cpp::Select(
        {go2cpp::RecvCase(channel)}, {},
        std::optional<go2cpp::ContextDuration>(30ms));
    CHECK(!result.selected);
    CHECK(result.status == ContextChannelStatus::kTimedOut);
    // disarm 之后没有等待中的 select 节点，cap0 发送应回到 wouldblock。
    CHECK(channel->TrySend(1) == FastStatus::kWouldBlock);
  });
}

/// @brief 与既有 `Channel<T, Cap>` 共用同一个 `Select`：两族通道可以混在
///        同一个 cases 列表里，命中同一个 SelectResult。
void TestSelectMixedWithChannel() {
  auto fiber_channel = std::make_shared<FiberChannel<int, 8>>();
  auto channel_data_plane = std::make_shared<go2cpp::Channel<int, 8>>();
  RunInFiber([fiber_channel, channel_data_plane] {
    CHECK(fiber_channel->TrySend(33) == FastStatus::kOk);
    CHECK(channel_data_plane->TrySend(44) == FastStatus::kOk);
    const SelectResult result = go2cpp::Select(
        {go2cpp::RecvCase(fiber_channel), go2cpp::RecvCase(channel_data_plane)});
    CHECK(result.selected);
    const auto value = result.Value<int>();
    CHECK(value.has_value());
    if (value.has_value()) {
      CHECK((result.index == 0 && *value == 33) ||
            (result.index == 1 && *value == 44));
    }
  });
}

/// @brief 关闭后 Select 必须返回 kClosed（不等待）。
void TestSelectClosed() {
  auto channel = std::make_shared<FiberChannel<int, 8>>();
  RunInFiber([channel] {
    channel->Close();
    const SelectResult result = go2cpp::Select({go2cpp::RecvCase(channel)});
    CHECK(result.selected);
    CHECK(result.ok == false);
    CHECK(result.status == ContextChannelStatus::kClosed);
  });
}

/// @brief 直接调用 arm 协议：登记 select 接收节点后 TrySend 必须完成它。
void TestSelectArmRecvDirect() {
  FiberChannel<int, 0> channel;  // main 线程绑定
  auto state = std::make_shared<go2cpp::detail::SelectWaitState>();
  CHECK(channel.ArmSelectRecv(state, 3));
  CHECK(channel.TrySend(42) == FastStatus::kOk);
  std::size_t index = 0;
  SelectProbe probe;
  CHECK(state->Take(&index, &probe));
  CHECK(index == 3);
  CHECK(probe.status == ContextChannelStatus::kReady);
  const auto value = probe.typed_value.As<int>();
  CHECK(value.has_value());
  CHECK(value.value_or(0) == 42);
}

/// @brief disarm 后 TrySend 不得完成已摘除的 select 节点。
void TestSelectDisarmDirect() {
  FiberChannel<int, 8> channel;
  auto state = std::make_shared<go2cpp::detail::SelectWaitState>();
  CHECK(channel.ArmSelectRecv(state, 0));
  channel.DisarmSelect(state);
  CHECK(channel.TrySend(7) == FastStatus::kOk);
  std::size_t index = 0;
  SelectProbe probe;
  CHECK(!state->Take(&index, &probe));
  CHECK(channel.Len() == 1);  // 值仍在通道里
}

/// @brief 直接调用 arm 发送协议：登记后 TryRecv 必须拿到值并完成 select。
void TestSelectArmSendDirect() {
  FiberChannel<int, 0> channel;
  auto state = std::make_shared<go2cpp::detail::SelectWaitState>();
  CHECK(channel.ArmSelectSend(state, 1, 99));
  int value = 0;
  CHECK(channel.TryRecv(value) == FastStatus::kOk);
  CHECK(value == 99);
  std::size_t index = 0;
  SelectProbe probe;
  CHECK(state->Take(&index, &probe));
  CHECK(index == 1);
  CHECK(probe.status == ContextChannelStatus::kReady);
}

/// @brief nil 通道：RecvCase(nullptr) 必须返回 kNil，不崩溃。
void TestSelectNilChannel() {
  std::shared_ptr<FiberChannel<int, 4>> channel;
  const auto result = go2cpp::Select({go2cpp::RecvCase(channel)});
  CHECK(result.selected);
  CHECK(result.status == ContextChannelStatus::kNil);
}

// ---- 3b. P1-① 异常安全回归 ----------------------------------------------

/// @brief 拷贝可抛、移动全 noexcept 的值类型。
///
/// FiberChannel 的契约只要求 nothrow move/default/dtor；copy 构造与 copy
/// 赋值仍允许抛异常，因此 arm 阶段必须把可抛的复制放到「提交」之前。
struct ThrowOnCopyValue {
  int value{0};
  static inline bool throw_on_copy = false;
  static inline int copy_ctors = 0;
  static inline int copy_assigns = 0;

  ThrowOnCopyValue() noexcept = default;
  explicit ThrowOnCopyValue(int v) noexcept : value(v) {}
  ThrowOnCopyValue(const ThrowOnCopyValue& other) : value(other.value) {
    ++copy_ctors;
    if (throw_on_copy) {
      throw std::runtime_error("ThrowOnCopyValue copy ctor");
    }
  }
  ThrowOnCopyValue(ThrowOnCopyValue&& other) noexcept : value(other.value) {}
  ThrowOnCopyValue& operator=(const ThrowOnCopyValue& other) {
    ++copy_assigns;
    if (throw_on_copy) {
      throw std::runtime_error("ThrowOnCopyValue copy assignment");
    }
    value = other.value;
    return *this;
  }
  ThrowOnCopyValue& operator=(ThrowOnCopyValue&& other) noexcept {
    value = other.value;
    return *this;
  }
  ~ThrowOnCopyValue() noexcept = default;
};

/// @brief P1-①：arm 阶段复制值抛异常时，已 park 的普通接收者必须被唤醒
///        （closed），不得永久 park；异常必须回传给调用方。
///
/// 回归点：旧实现先 `state->TrySelect()` 提交、再 `*receiver->out = value`
/// 拷贝赋值；拷贝抛异常后接收者节点仍挂在接收队列且永远不会被唤醒。
/// 现在复制先发生在局部对象上（copy_ctors >= 1），提交后只做 nothrow
/// 移动赋值（copy_assigns == 0），失败路径摘除节点并以 closed 唤醒接收者。
void TestSelectSendCopyFailureWakesReceiver() {
  using Channel = FiberChannel<ThrowOnCopyValue, 0>;
  auto channel = std::make_shared<Channel>();
  auto receiver_status = std::make_shared<std::atomic<int>>(-1);
  auto select_threw = std::make_shared<std::atomic<bool>>(false);
  auto select_notify = std::make_shared<std::atomic<bool>>(false);

  ThrowOnCopyValue::throw_on_copy = false;
  ThrowOnCopyValue::copy_ctors = 0;
  ThrowOnCopyValue::copy_assigns = 0;

  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto receiver = scheduler.spawn([channel, receiver_status] {
    ThrowOnCopyValue out;
    receiver_status->store(static_cast<int>(channel->Recv(out)));
  });
  auto sender = scheduler.spawn([channel, select_threw, select_notify] {
    std::this_thread::sleep_for(20ms);  // 让接收者先挂到等待队列并 park
    auto state = std::make_shared<go2cpp::detail::SelectWaitState>();
    bool notify = false;
    ThrowOnCopyValue::throw_on_copy = true;
    try {
      (void)channel->ArmSelectSendLocked(state, 0, ThrowOnCopyValue(42),
                                         &notify);
    } catch (const std::runtime_error&) {
      select_threw->store(true);
    }
    ThrowOnCopyValue::throw_on_copy = false;
    select_notify->store(notify);
  });

  const bool receiver_woke = receiver->wait_for(2s);
  CHECK(receiver_woke);
  CHECK(sender->wait_for(2s));
  if (!receiver_woke) {
    // 变异/旧实现兜底：接收者永久 park 时在 worker 线程 Close，避免
    // shutdown 卡住；上面 CHECK(receiver_woke) 已经记录了失败。
    auto closer = scheduler.spawn([channel] { channel->Close(); });
    CHECK(closer->wait_for(2s));
    CHECK(receiver->wait_for(2s));
  }
  scheduler.shutdown();

  CHECK(select_threw->load());
  CHECK(!select_notify->load());
  CHECK(receiver_status->load() == static_cast<int>(FastStatus::kClosed));
  CHECK(ThrowOnCopyValue::copy_ctors >= 1);  // 复制发生在提交前
  CHECK(ThrowOnCopyValue::copy_assigns == 0);
}

// ---- 4. 跨线程误用（abort） ----------------------------------------------

#ifndef _WIN32
/// @brief 首次绑定后再从另一个线程调用：必须 SIGABRT，不静默降级。
void TestCrossThreadAbort() {
  struct rlimit limit {
    0, 0
  };
  ::setrlimit(RLIMIT_CORE, &limit);
  const pid_t pid = ::fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    // 子进程：main 线程先绑定，再让另一个线程调用。
    go2cpp::FiberChannel<int, 8> channel;
    (void)channel.TrySend(1);
    std::thread misuser([&channel] { (void)channel.TrySend(2); });
    misuser.join();
    std::_Exit(0);  // 走到这里说明没有 abort
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  CHECK(WIFSIGNALED(status));
  if (WIFSIGNALED(status)) {
    CHECK(WTERMSIG(status) == SIGABRT);
  }
}
#endif

// ---- 5. 随机对拍 ----------------------------------------------------------

/// @brief 单线程 20 万步随机 Try 操作，与 std::deque 模型逐值对拍。
void TestRandomTryModel() {
  FiberChannel<std::uint64_t, 64> channel;
  std::deque<std::uint64_t> model;
  std::mt19937_64 engine(20261124);
  std::uniform_int_distribution<int> op(0, 2);
  std::uint64_t next = 0;
  for (int step = 0; step < 200000; ++step) {
    const int kind = op(engine);
    if (kind == 0 || model.empty()) {
      const FastStatus status = channel.TrySend(next);
      if (model.size() == 64) {
        CHECK(status == FastStatus::kWouldBlock);
      } else {
        CHECK(status == FastStatus::kOk);
        model.push_back(next);
        ++next;
      }
    } else if (kind == 1 || model.size() >= 64) {
      std::uint64_t value = 0;
      const FastStatus status = channel.TryRecv(value);
      CHECK(status == FastStatus::kOk);
      CHECK(value == model.front());
      model.pop_front();
    } else {
      std::uint64_t value = 0;
      CHECK(channel.TryRecv(value) == FastStatus::kOk);
      CHECK(value == model.front());
      model.pop_front();
    }
  }
  CHECK(channel.Len() == model.size());
  while (!model.empty()) {
    std::uint64_t value = 0;
    CHECK(channel.TryRecv(value) == FastStatus::kOk);
    CHECK(value == model.front());
    model.pop_front();
  }
}

// ---- 6. 五个真实场景 ------------------------------------------------------

/// @brief 场景 1：三级流水线（producer -> filter -> collector）。
void ScenarioPipeline() {
  auto raw = std::make_shared<FiberChannel<int, 64>>();
  auto doubled = std::make_shared<FiberChannel<int, 64>>();
  constexpr int kCount = 2000;
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  auto producer = scheduler.spawn([raw] {
    for (int i = 0; i < kCount; ++i) {
      CHECK(raw->Send(i) == FastStatus::kOk);
    }
    raw->Close();
  });
  auto filter = scheduler.spawn([raw, doubled] {
    for (;;) {
      int value = 0;
      const FastStatus status = raw->Recv(value);
      if (status == FastStatus::kClosed) {
        break;
      }
      CHECK(status == FastStatus::kOk);
      CHECK(doubled->Send(value * 2) == FastStatus::kOk);
    }
    doubled->Close();
  });
  auto collected = std::make_shared<std::atomic<long long>>(0);
  auto count = std::make_shared<std::atomic<int>>(0);
  auto collector = scheduler.spawn([doubled, collected, count] {
    for (;;) {
      int value = 0;
      const FastStatus status = doubled->Recv(value);
      if (status == FastStatus::kClosed) {
        break;
      }
      CHECK(status == FastStatus::kOk);
      collected->fetch_add(value, std::memory_order_relaxed);
      count->fetch_add(1, std::memory_order_relaxed);
    }
  });
  CHECK(producer->wait_for(60s));
  CHECK(filter->wait_for(60s));
  CHECK(collector->wait_for(60s));
  scheduler.shutdown();
  CHECK(count->load(std::memory_order_relaxed) == kCount);
  CHECK(collected->load(std::memory_order_relaxed) ==
        static_cast<long long>(kCount) * (kCount - 1));
}

/// @brief 场景 2：cap0 请求-响应（request/response 各一条 rendezvous 通道）。
void ScenarioRequestResponse() {
  auto request = std::make_shared<FiberChannel<int, 0>>();
  auto response = std::make_shared<FiberChannel<int, 0>>();
  constexpr int kCount = 500;
  RunFiberPair(
      [request, response] {
        for (int i = 0; i < kCount; ++i) {
          CHECK(request->Send(i) == FastStatus::kOk);
          int reply = -1;
          CHECK(response->Recv(reply) == FastStatus::kOk);
          CHECK(reply == i * 10);
        }
      },
      [request, response] {
        for (int i = 0; i < kCount; ++i) {
          int value = -1;
          CHECK(request->Recv(value) == FastStatus::kOk);
          CHECK(value == i);
          CHECK(response->Send(value * 10) == FastStatus::kOk);
        }
      });
}

/// @brief 场景 3：三个生产者汇聚到同一个日志通道。
void ScenarioLogAggregation() {
  auto log = std::make_shared<FiberChannel<int, 64>>();
  constexpr int kProducers = 3;
  constexpr int kPerProducer = 300;
  auto received = std::make_shared<std::atomic<int>>(0);
  auto sum = std::make_shared<std::atomic<long long>>(0);
  Scheduler scheduler(SingleWorkerConfig());
  scheduler.start();
  std::vector<std::shared_ptr<go2cpp::Task>> tasks;
  for (int producer = 0; producer < kProducers; ++producer) {
    tasks.push_back(scheduler.spawn([log, producer] {
      for (int i = 0; i < kPerProducer; ++i) {
        CHECK(log->Send(producer * kPerProducer + i) == FastStatus::kOk);
      }
    }));
  }
  tasks.push_back(scheduler.spawn([log, received, sum] {
    constexpr int kExpected = kProducers * kPerProducer;
    for (int i = 0; i < kExpected; ++i) {
      int value = 0;
      CHECK(log->Recv(value) == FastStatus::kOk);
      sum->fetch_add(value, std::memory_order_relaxed);
      received->fetch_add(1, std::memory_order_relaxed);
    }
  }));
  for (auto& task : tasks) {
    CHECK(task->wait_for(60s));
  }
  scheduler.shutdown();
  CHECK(received->load(std::memory_order_relaxed) ==
        kProducers * kPerProducer);
  CHECK(sum->load(std::memory_order_relaxed) ==
        static_cast<long long>(kProducers * kPerProducer) *
            (kProducers * kPerProducer - 1) / 2);
}

/// @brief 场景 4：关闭排空——发送 100 条后 Close，消费者排空后看到关闭。
void ScenarioCloseDrain() {
  auto channel = std::make_shared<FiberChannel<int, 64>>();
  constexpr int kCount = 100;
  auto seen = std::make_shared<std::atomic<int>>(0);
  RunFiberPair(
      [channel] {
        for (int i = 0; i < kCount; ++i) {
          CHECK(channel->Send(i) == FastStatus::kOk);
        }
        channel->Close();
      },
      [channel, seen] {
        for (;;) {
          int value = 0;
          const FastStatus status = channel->Recv(value);
          if (status == FastStatus::kClosed) {
            CHECK(value == 0);
            break;
          }
          CHECK(status == FastStatus::kOk);
          CHECK(value == seen->load(std::memory_order_relaxed));
          seen->fetch_add(1, std::memory_order_relaxed);
        }
      });
  CHECK(seen->load(std::memory_order_relaxed) == kCount);
}

/// @brief 场景 5：容量 4 的背压——快生产者被慢消费者反复 park/唤醒。
void ScenarioBackpressure() {
  auto channel = std::make_shared<FiberChannel<int, 4>>();
  constexpr int kCount = 1000;
  auto consumed = std::make_shared<std::atomic<int>>(0);
  RunFiberPair(
      [channel] {
        for (int i = 0; i < kCount; ++i) {
          CHECK(channel->Send(i) == FastStatus::kOk);
        }
        channel->Close();
      },
      [channel, consumed] {
        for (;;) {
          int value = 0;
          const FastStatus status = channel->Recv(value);
          if (status == FastStatus::kClosed) {
            break;
          }
          CHECK(status == FastStatus::kOk);
          CHECK(value == consumed->load(std::memory_order_relaxed));
          consumed->fetch_add(1, std::memory_order_relaxed);
          if (consumed->load(std::memory_order_relaxed) % 100 == 0) {
            std::this_thread::sleep_for(1ms);
          }
        }
      });
  CHECK(consumed->load(std::memory_order_relaxed) == kCount);
}

}  // namespace

int main(int argc, char** argv) {
  // `--try-only`：只跑不启动 Scheduler 的 Try 快路径/随机对拍用例。
  // FiberChannel 的并发面（Fiber park/wake）依赖自定义栈，TSan 下会产生
  // shadow stack 假阳性；run_tsan.sh 只把它作为无 Scheduler 路径的烟测，
  // 真正的并发 race 检测由 test_select_thread_stress/test_channel_data_plane 覆盖。
  bool try_only = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--try-only") {
      try_only = true;
    }
  }
  std::printf("=== Go2Cpp FiberChannel 测试 ===\n");
  // 实例化 self()，让 ChannelBase 内的 static_assert 参与本次编译。
  {
    FiberChannel<int, 0> contract_channel;
    (void)contract_channel.self();
    (void)static_cast<const FiberChannel<int, 0>&>(contract_channel).self();
  }

  TestTryFastPathCap64();
  TestTryFastPathCap1();
  TestTryFastPathCap0();
  TestStringPayload();
  TestDestructorReclaimsElements();

  if (!try_only) {
    TestFiberPairCap0();
    TestFiberPairCap64();
    TestCap64WakeDeliversOut();
    TestCloseWakesBlockedReceiver();
    TestCloseWakesBlockedSender();

    TestSelectMultipleReady();
    TestSelectDefaultOnEmpty();
    TestSelectWaitsForFiberSend();
    TestSelectSendWaits();
    TestSelectTimeout();
    TestSelectMixedWithChannel();
    TestSelectClosed();
    TestSelectArmRecvDirect();
    TestSelectDisarmDirect();
    TestSelectArmSendDirect();
    TestSelectNilChannel();
    TestSelectSendCopyFailureWakesReceiver();
  }

#ifndef _WIN32
  if (!try_only) {
    TestCrossThreadAbort();
  }
#endif

  TestRandomTryModel();

  if (!try_only) {
    ScenarioPipeline();
    ScenarioRequestResponse();
    ScenarioLogAggregation();
    ScenarioCloseDrain();
    ScenarioBackpressure();
  }

  std::printf("[fiber-channel] checks=%d failures=%d\n", g_checks.load(),
              g_failures.load());
  if (g_failures.load() != 0) {
    std::fprintf(stderr, "[fiber-channel] failures=%d\n", g_failures.load());
    return 1;
  }
  std::printf("[fiber-channel] all checks passed\n");
  return 0;
}
