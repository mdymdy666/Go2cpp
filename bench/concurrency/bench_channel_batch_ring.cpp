// C++ 数据面 Channel 对照基准（5 维 + 1 项批量收益），与 Go 版同窗口跑。
// 编译（在真树根）：g++ -std=c++20 -O2 -Iinclude bench/concurrency/bench_channel_batch_ring.cpp \
//   -L.build-conc9 -lgo2cpp_channel -lgo2cpp_scheduler -lgo2cpp_context \
//   -lgo2cpp_fiber -lgo2cpp_error -lgo2cpp_log -pthread -ldl -o .build-conc9/bench_channel_batch
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

#include "go2cpp/concurrency/channel_data_plane.hpp"
#include "go2cpp/concurrency/select.hpp"

namespace {
using namespace go2cpp;
using Clock = std::chrono::steady_clock;

constexpr int kRounds = 5;

double Median(std::vector<double> samples) {
  std::sort(samples.begin(), samples.end());
  return samples[samples.size() / 2];
}

template <typename Fn>
void Run(const char* name, int n, Fn&& fn) {
  std::vector<double> samples;
  samples.reserve(kRounds);
  for (int i = 0; i < kRounds; ++i) {
    samples.push_back(fn(n));
  }
  double sum = 0.0;
  for (double sample : samples) {
    sum += sample;
  }
  const double mean = sum / static_cast<double>(samples.size());
  double variance = 0.0;
  for (double sample : samples) {
    variance += (sample - mean) * (sample - mean);
  }
  variance /= static_cast<double>(samples.size());
  const double cv = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
  double min_value = samples.front();
  for (double sample : samples) {
    min_value = std::min(min_value, sample);
  }
  std::printf("DIM %-14s %10.2f ns/op median=%.2f min=%.2f cv=%.2f%%\n",
              name, Median(samples), Median(samples), min_value, cv);
}

double BufferedSingle(int n) {
  Channel<int, 64> channel;
  int received = 0;
  const auto start = Clock::now();
  std::thread producer([&] {
    for (int i = 0; i < n; ++i) {
      (void)channel.Send(i);
    }
    channel.Close();
  });
  int value = 0;
  while (channel.Recv(value) == FastStatus::kOk) {
    ++received;
  }
  producer.join();
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double BufferedTry64(int n) {
  Channel<int, 64> channel;
  const auto start = Clock::now();
  std::thread producer([&] {
    for (int i = 0; i < n; ++i) {
      while (channel.TrySend(i) == FastStatus::kWouldBlock) {
        std::this_thread::yield();
      }
    }
    channel.Close();
  });
  int value = 0;
  while (channel.Recv(value) == FastStatus::kOk) {
  }
  producer.join();
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double BufferedBatch64(int n) {
  Channel<int, 256> channel;
  const auto start = Clock::now();
  std::thread producer([&] {
    std::vector<int> buffer(64);
    int sent = 0;
    while (sent < n) {
      int chunk = std::min(64, n - sent);
      for (int i = 0; i < chunk; ++i) {
        buffer[static_cast<std::size_t>(i)] = sent + i;
      }
      const std::size_t done = channel.TrySendBatch(
          buffer.data(), static_cast<std::size_t>(chunk));
      if (done == 0) {
        std::this_thread::yield();
        continue;
      }
      sent += static_cast<int>(done);
    }
    channel.Close();
  });
  std::vector<int> out(64);
  while (!channel.IsClosed() || channel.Len() != 0) {
    (void)channel.TryRecvBatch(out.data(), out.size());
  }
  producer.join();
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double Unbuffered(int n) {
  Channel<int, 0> channel;
  const auto start = Clock::now();
  std::thread producer([&] {
    for (int i = 0; i < n; ++i) {
      (void)channel.Send(i);
    }
    channel.Close();
  });
  int value = 0;
  while (channel.Recv(value) == FastStatus::kOk) {
  }
  producer.join();
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double SelectTwo(int n) {
  auto a = std::make_shared<Channel<int, 2>>();
  auto b = std::make_shared<Channel<int, 2>>();
  const auto start = Clock::now();
  for (int i = 0; i < n; ++i) {
    if (i % 2 == 0) {
      (void)a->TrySend(1);
    } else {
      (void)b->TrySend(1);
    }
    auto result = Select(std::initializer_list<SelectCase>{RecvCase(a), RecvCase(b)});
    (void)result;
  }
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

// 复用 case 表：把 14 个 std::function 的构造/析构移出计时循环，用于
// 拆分「SelectCase 构造」与「probe/锁/值搬运」两段成本（物理下限证据）。
double SelectTwoReuse(int n) {
  auto a = std::make_shared<Channel<int, 2>>();
  auto b = std::make_shared<Channel<int, 2>>();
  std::vector<SelectCase> cases;
  cases.reserve(2);
  cases.push_back(RecvCase(a));
  cases.push_back(RecvCase(b));
  const auto start = Clock::now();
  for (int i = 0; i < n; ++i) {
    if (i % 2 == 0) {
      (void)a->TrySend(1);
    } else {
      (void)b->TrySend(1);
    }
    auto result = Select(cases);
    (void)result;
  }
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double SelectFour(int n) {
  std::vector<std::shared_ptr<Channel<int, 2>>> channels;
  channels.reserve(4);
  for (int i = 0; i < 4; ++i) {
    channels.push_back(std::make_shared<Channel<int, 2>>());
  }
  const auto start = Clock::now();
  for (int i = 0; i < n; ++i) {
    (void)channels[static_cast<std::size_t>(i % 4)]->TrySend(1);
    auto result = Select(std::initializer_list<SelectCase>{
        RecvCase(channels[0]), RecvCase(channels[1]), RecvCase(channels[2]),
        RecvCase(channels[3])});
    (void)result;
  }
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         n;
}

double CloseDrain(int n) {
  const auto start = Clock::now();
  int total = 0;
  for (int r = 0; r < n; ++r) {
    Channel<int, 8> channel;
    for (int i = 0; i < 8; ++i) {
      (void)channel.TrySend(i);
    }
    channel.Close();
    std::vector<int> out(8);
    std::size_t got = 0;
    while ((got = channel.TryRecvBatch(out.data(), out.size())) != 0) {
      total += static_cast<int>(got);
    }
  }
  (void)total;
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         (n * 8.0);
}
}  // namespace

int main() {
  const bool fast = std::getenv("CONC_BENCH_FAST") != nullptr;
  const bool slim = std::getenv("CONC_BENCH_SLIM") != nullptr;
  const int big = fast ? 2000 : 1000000;
  const int small = fast ? 500 : 100000;
  Run("cap64_1p1c", big, BufferedSingle);
  if (!slim) {
    Run("cap64_trysend", big, BufferedTry64);
    Run("cap1024_1p1c", big, BufferedSingle);
    Run("cap0_1p1c", small, Unbuffered);
  }
  Run("select2", small, SelectTwo);
  Run("select2_reuse", small, SelectTwoReuse);
  Run("select4", small, SelectFour);
  Run("close_drain8", small, CloseDrain);
  if (!slim) {
    Run("batch64_1p1c", big, BufferedBatch64);
  }
  return 0;
}
