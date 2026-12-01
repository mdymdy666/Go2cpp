// 吞吐对照 B 组（值语义侧）：与 bench_core_shared.cpp 逐步同构，
// 但对象全部在栈上、传递用引用/值，零引用计数、零堆分配。
//
// 编译：g++ -std=c++20 -O2 bench_core_value.cpp -o bench_core_value

#include <cstdint>

#include "bench_common.hpp"

namespace value_core {

struct Counter {
  std::int64_t N;
};

struct Pair {
  std::int64_t Left;
  std::int64_t Right;
};

volatile std::int64_t sink = 0;

void bump(Counter& c, std::int64_t d) { c.N += d; }

Counter newCounter(std::int64_t start) { return Counter{start}; }

Pair movePair(Pair p, std::int64_t dx, std::int64_t dy) {
  p.Left += dx;
  p.Right += dy;
  return p;
}

std::int64_t sum(const Counter& c) { return c.N; }

void core_main() {
  Counter p{1};
  bump(p, 2);
  sink = sink + p.N;

  Counter q = newCounter(10);
  bump(q, 5);
  sink = sink + q.N;

  Pair pair{1, 2};
  Pair r = movePair(pair, 10, 5);
  sink = sink + r.Left + r.Right;

  sink = sink + sum(p);

  if (q.N > 10) {
    sink = sink + 1;
  }
}

}  // namespace value_core

int main(int argc, char** argv) {
  const long iters = argc > 1 ? std::atol(argv[1]) : 200000;
  const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;

  void (*volatile fn)() = &value_core::core_main;
  gcbench::run("value_core", iters, rounds, [&] { fn(); });
  return 0;
}
