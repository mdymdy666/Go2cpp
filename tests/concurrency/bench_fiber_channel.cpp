/**
 * @file bench_fiber_channel.cpp
 * @brief FiberChannel 独立基准（1P1C Fiber cap0/cap64 + 单线程 try）。
 *
 * 背景：`docs/reports/t3/module-audit-core-v2.md` P3 指出 FiberChannel 只能
 * 借 `go2cpp_channel_data_plane_bench` 的 `fiber-fc-*` 行观测，没有独立目标。本
 * 目标把同样的场景拆成独立可执行，口径与 `bench_channel_data_plane.cpp` 一致：
 *  - `fiber-fc-cap0` / `fiber-fc-cap64`：两个受管 Fiber 在同一 Scheduler
 *    （1P/1M）上完成 200k 次阻塞 Send/Recv。`FiberChannel` 在构造/首次使用
 *    时绑定 Scheduler 线程，不能跨 Scheduler 复用，因此**每轮新建通道 +
 *    Scheduler**（与 `RunFiberPairFresh` 相同）；
 *  - `fc-try-1T`：单线程 TryRecv+TrySend 交替 200 万次，隔离 ring 固定成本。
 *
 * 输出：主行与 `go2cpp_channel_data_plane_bench` 同格式
 * `median/min ns/op bad=`；缩进的 `#` 行额外给出每轮原始样本与样本 CV
 * （总体标准差 / 均值，n 轮），便于脱离 bench-suite 单独记录波动。
 *
 * 构建 / 运行：
 *   cmake -S . -B .build-fcbench -G Ninja -DCMAKE_BUILD_TYPE=Release \
 *         -DGO2CPP_BUILD_TESTS=ON
 *   ninja -C .build-fcbench go2cpp_fiber_channel_bench -j4
 *   taskset -c 2,3 ./.build-fcbench/go2cpp_fiber_channel_bench 200000 5
 */

#include "go2cpp/concurrency/fiber_channel.hpp"
#include "go2cpp/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

/// @brief 防止编译器把结果优化掉。
inline void Escape(std::uint64_t value) {
  static volatile std::uint64_t sink = 0;
  sink = sink + value;
}

struct Samples {
  std::vector<double> values;

  void Add(double value) { values.push_back(value); }
  double Min() const { return *std::min_element(values.begin(), values.end()); }
  double Median() const {
    std::vector<double> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    return sorted[sorted.size() / 2];
  }

  /// @brief 样本 CV（总体标准差 / 均值 × 100%）；少于 2 个样本时返回 0。
  double Cv() const {
    if (values.size() < 2) {
      return 0.0;
    }
    double sum = 0.0;
    for (const double value : values) {
      sum += value;
    }
    const double mean = sum / static_cast<double>(values.size());
    if (mean == 0.0) {
      return 0.0;
    }
    double squared = 0.0;
    for (const double value : values) {
      const double delta = value - mean;
      squared += delta * delta;
    }
    const double stddev =
        std::sqrt(squared / static_cast<double>(values.size()));
    return stddev / mean * 100.0;
  }
};

/// @brief 主行格式与 `go2cpp_channel_data_plane_bench` 完全一致。
void PrintRow(const char* label, const Samples& samples,
              std::uint64_t bad) {
  std::printf("  %-26s median %8.2f  min %8.2f  ns/op  bad=%llu\n", label,
              samples.Median(), samples.Min(),
              static_cast<unsigned long long>(bad));
  std::printf("    # samples ns/op:");
  for (const double value : samples.values) {
    std::printf(" %.2f", value);
  }
  std::printf("  CV %.1f%% (n=%zu)\n", samples.Cv(), samples.values.size());
  std::fflush(stdout);
}

/// @brief Fiber 1P1C：两个 Fiber 在同一 Scheduler（1P/1M）上收发。
///
/// `FiberChannel` 每轮新建并绑定当轮 worker，避免跨 Scheduler 复用。
template <typename ChannelT>
double RunFiberPairFresh(std::uint64_t total,
                         std::atomic<std::uint64_t>* bad) {
  auto channel = std::make_shared<ChannelT>();
  go2cpp::SchedulerConfig config;
  config.processor_count = 1;
  config.max_workers = 1;
  config.min_workers = 1;
  config.idle_wait = 1ms;
  go2cpp::Scheduler scheduler(config);
  scheduler.start();
  std::atomic<std::uint64_t> errors{0};
  const auto start = Clock::now();
  auto producer = scheduler.spawn([channel, total] {
    for (std::uint64_t i = 0; i < total; ++i) {
      channel->Send(i);
    }
  });
  auto consumer = scheduler.spawn([channel, total, &errors] {
    for (std::uint64_t i = 0; i < total; ++i) {
      std::uint64_t value = 0;
      if (channel->Recv(value) != go2cpp::FastStatus::kOk || value != i) {
        errors.fetch_add(1, std::memory_order_relaxed);
      }
    }
  });
  const bool ok = producer->wait_for(120s) && consumer->wait_for(120s);
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now() - start);
  scheduler.shutdown();
  if (!ok) {
    std::fprintf(stderr, "[bench] fiber-fc pair timed out\n");
    std::abort();
  }
  bad->fetch_add(errors.load(std::memory_order_relaxed),
                 std::memory_order_relaxed);
  return static_cast<double>(elapsed.count()) /
         static_cast<double>(total);
}

template <typename ChannelT>
void BenchFiberPairFresh(const char* label, std::uint64_t total, int reps,
                         std::atomic<std::uint64_t>* bad) {
  Samples samples;
  for (int i = 0; i < reps; ++i) {
    samples.Add(RunFiberPairFresh<ChannelT>(total, bad));
  }
  PrintRow(label, samples, bad->load());
}

/// @brief 单线程快路径：TryRecv + TrySend 交替（ring 恒非空/非满）。
template <typename ChannelT>
double RunSingleThreadTry(ChannelT& channel) {
  constexpr std::uint64_t kIters = 2000000;
  for (std::uint64_t i = 0; i < 1024; ++i) {
    channel.TrySend(i);
  }
  const auto start = Clock::now();
  std::uint64_t sum = 0;
  for (std::uint64_t i = 0; i < kIters; ++i) {
    std::uint64_t value = 0;
    channel.TryRecv(value);
    channel.TrySend(value + 1);
    sum += value;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now() - start);
  Escape(sum);
  return static_cast<double>(elapsed.count()) /
         static_cast<double>(kIters);
}

template <typename ChannelT>
void BenchTry(const char* label) {
  ChannelT channel;
  Samples samples;
  for (int i = 0; i < 3; ++i) {
    samples.Add(RunSingleThreadTry(channel));
  }
  PrintRow(label, samples, 0);
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint64_t total =
      argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200000;
  const int reps = argc > 2 ? std::atoi(argv[2]) : 5;
  std::printf("=== FiberChannel bench: total=%llu reps=%d ===\n",
              static_cast<unsigned long long>(total), reps);

  std::atomic<std::uint64_t> bad{0};
  std::printf("[Fiber 1P1C，1P/1M]\n");
  BenchFiberPairFresh<go2cpp::FiberChannel<std::uint64_t, 0>>(
      "fiber-fc-cap0", total, reps, &bad);
  BenchFiberPairFresh<go2cpp::FiberChannel<std::uint64_t, 64>>(
      "fiber-fc-cap64", total, reps, &bad);

  std::printf("[单线程快路径]\n");
  BenchTry<go2cpp::FiberChannel<std::uint64_t, 1024>>("fc-try-1T");

  std::printf("[汇总] bad=%llu\n",
              static_cast<unsigned long long>(bad.load()));
  return bad.load() == 0 ? 0 : 1;
}
