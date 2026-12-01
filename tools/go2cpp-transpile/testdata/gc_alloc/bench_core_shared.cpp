// 吞吐对照 B 组（shared_ptr 侧）：与 -gc-model 生成代码逐行同构的
// 手写 shared_ptr 版本，但把 println 换成 volatile sink 累加。
//
// 目的：A 组（bench_shared vs bench_value，含 5 次 println）的耗时被
// iostream 格式化主导，掩盖了引用计数的真实成本；B 组去掉 I/O，只保留
// 对象创建/传参/返回/销毁，测「纯所有权开销」。
//
// 编译：g++ -std=c++20 -O2 bench_core_shared.cpp -o bench_core_shared

#include <cstdint>
#include <memory>

#include "bench_common.hpp"

namespace shared_core {

struct Counter {
  std::int64_t N;
};

struct Pair {
  std::int64_t Left;
  std::int64_t Right;
};

volatile std::int64_t sink = 0;

void bump(std::shared_ptr<Counter> c, std::int64_t d) { c->N += d; }

std::shared_ptr<Counter> newCounter(std::int64_t start) {
  return std::make_shared<Counter>(Counter{start});
}

std::shared_ptr<Pair> movePair(std::shared_ptr<Pair> p, std::int64_t dx, std::int64_t dy) {
  p->Left += dx;
  p->Right += dy;
  return p;
}

std::int64_t sum(std::shared_ptr<Counter> c) { return c->N; }

void core_main() {
  auto p = std::make_shared<Counter>(Counter{1});
  bump(p, 2);
  sink = sink + p->N;

  auto q = newCounter(10);
  bump(q, 5);
  sink = sink + q->N;

  auto pair = std::make_shared<Pair>(Pair{1, 2});
  auto r = movePair(pair, 10, 5);
  sink = sink + r->Left + r->Right;

  sink = sink + sum(p);

  if (q->N > 10) {
    sink = sink + 1;
  }
}

}  // namespace shared_core

int main(int argc, char** argv) {
  const long iters = argc > 1 ? std::atol(argv[1]) : 200000;
  const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;

  void (*volatile fn)() = &shared_core::core_main;
  gcbench::run("shared_ptr_core", iters, rounds, [&] { fn(); });
  return 0;
}
