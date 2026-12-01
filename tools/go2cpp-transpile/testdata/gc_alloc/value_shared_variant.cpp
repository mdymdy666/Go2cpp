// 「值语义版改成 shared_ptr」的变异体：同一段 gc_ptrs 逻辑，但所有对象
// 改回 std::shared_ptr 管理。用于证明分配计数桩能区分 RC 与非 RC：
// 值语义版业务分配 0 次，本变异体 3 次（p/q/pair 各一次 make_shared；
// movePair 返回的是同一个指针，不再分配）。
//
// 编译：g++ -std=c++20 -O2 value_shared_variant.cpp -o value_shared_variant

#include <cstdint>
#include <iostream>
#include <memory>

namespace shared_variant {

struct Counter {
  std::int64_t N;
};

struct Pair {
  std::int64_t Left;
  std::int64_t Right;
};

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

void value_main() {
  auto p = std::make_shared<Counter>(Counter{1});
  bump(p, 2);
  std::cerr << p->N << "\n";

  auto q = newCounter(10);
  bump(q, 5);
  std::cerr << q->N << "\n";

  auto pair = std::make_shared<Pair>(Pair{1, 2});
  auto r = movePair(pair, 10, 5);
  std::cerr << r->Left << " " << r->Right << "\n";
  std::cerr << sum(p) << "\n";

  if (q->N > 10) {
    std::cerr << "big" << "\n";
  }
}

}  // namespace shared_variant

int main() {
  shared_variant::value_main();
  return 0;
}
