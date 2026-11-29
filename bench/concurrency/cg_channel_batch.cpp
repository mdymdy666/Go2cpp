// 单线程批量环 cachegrind 目标：只测“64 条一批入环+出环”，无 park/自旋，
// 供 concurrency 模块 ⑥ 的 Ir/D1/LL 证据（WSL2 无 PMU，cachegrind 为模拟口径）。
#include <cstdio>

#include "go2cpp/concurrency/channel_data_plane.hpp"

int main() {
  go2cpp::Channel<int, 4096> channel;
  constexpr int kRounds = 3000;  // 3000 * 64 = 192000 条
  long long sum = 0;
  int input[64] = {};
  int output[64] = {};
  for (int round = 0; round < kRounds; ++round) {
    for (int i = 0; i < 64; ++i) {
      input[i] = i;
    }
    std::size_t sent = 0;
    while (sent < 64) {
      const std::size_t n = channel.TrySendBatch(input + sent, 64 - sent);
      sent += n;
      if (n == 0) {
        std::fprintf(stderr, "unexpected full\n");
        return 2;
      }
    }
    std::size_t received = 0;
    while (received < 64) {
      const std::size_t n = channel.TryRecvBatch(output + received, 64 - received);
      received += n;
      if (n == 0) {
        std::fprintf(stderr, "unexpected empty\n");
        return 3;
      }
    }
    for (int i = 0; i < 64; ++i) {
      sum += output[i];
    }
  }
  std::printf("sum=%lld\n", sum);
  return 0;
}
