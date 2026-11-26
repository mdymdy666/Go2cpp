#include <atomic>
#include <mutex>
/**
 * @file tests/distributed/test_fencing.cpp
 * @brief FencingGuard 单测：单调性 / 校验 / 高水位恢复 / 并发唯一性。
 */
#include "go2cpp/distributed/fencing.hpp"

#include <cstdio>
#include <set>
#include <thread>
#include <vector>

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(x)                                                        \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(x)) {                                                         \
      ++g_fail;                                                         \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);          \
    }                                                                   \
  } while (0)

int main() {
  using go2cpp::distributed::FencingGuard;
  using go2cpp::distributed::FencingToken;

  // 1) 单调性 + 校验语义
  {
    FencingGuard g;
    CHECK(g.high_water() == 0);
    const FencingToken a = g.Issue();
    const FencingToken b = g.Issue();
    CHECK(a == 1);
    CHECK(b == 2);
    CHECK(g.Validate(b));      // 更大 → 接受
    CHECK(!g.Validate(a));     // 更小 → 拒绝
    CHECK(!g.Validate(b));     // 相等 → 拒绝
    CHECK(!g.Validate(0));     // 无效 → 拒绝
    CHECK(g.high_water() == 2);
    CHECK(g.SetHighWater(5));  // 恢复高水位
    CHECK(!g.SetHighWater(3)); // 更小 → 忽略
    CHECK(g.high_water() == 5);
  }

  // 2) 并发 Issue：6400 个 token 全唯一且覆盖 1..6400
  {
    FencingGuard g;
    constexpr int kThreads = 64;
    constexpr int kPerThread = 100;
    std::vector<std::thread> threads;
    std::vector<FencingToken> tokens;
    tokens.reserve(kThreads * kPerThread);
    std::mutex mu;
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&] {
        std::vector<FencingToken> local;
        local.reserve(kPerThread);
        for (int i = 0; i < kPerThread; ++i) {
          local.push_back(g.Issue());
        }
        std::lock_guard<std::mutex> lock(mu);
        tokens.insert(tokens.end(), local.begin(), local.end());
      });
    }
    for (auto& th : threads) {
      th.join();
    }
    CHECK(tokens.size() == kThreads * kPerThread);
    const std::set<FencingToken> unique(tokens.begin(), tokens.end());
    CHECK(unique.size() == tokens.size());
    CHECK(*unique.begin() == 1);
    CHECK(*unique.rbegin() == kThreads * kPerThread);
  }

  // 3) 并发 Validate：同一 token 只有一个赢家
  {
    FencingGuard g;
    g.Issue();
    const FencingToken token = g.Issue();  // 2
    constexpr int kThreads = 16;
    std::atomic<int> winners{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&] {
        if (g.Validate(token)) {
          ++winners;
        }
      });
    }
    for (auto& th : threads) {
      th.join();
    }
    CHECK(winners.load() == 1);
    CHECK(g.high_water() == token);
  }

  std::printf("[fencing] checks=%d failures=%d\n", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
