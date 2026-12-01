// gc_ptrs 的手写「值语义」等价实现：能证明不逃逸/不共享的 *T 降级为
// 栈对象 + 值传递/引用 —— 零引用计数、零堆分配。
//
// 与 Go 源的对应关系：
//   p := &Counter{N: 1}       -> Counter p{1};
//   bump(p, 2)                -> bump(p, 2)（引用传参）
//   q := newCounter(10)       -> Counter q = newCounter(10)（返回值）
//   pair := &Pair{1, 2}       -> Pair pair{1, 2};
//   r := movePair(pair, 10,5) -> Pair r = movePair(pair, 10, 5)（传值）
//   sum(p)                    -> sum(p)（const 引用）
//
// 注意：Go 的 movePair 修改的是同一对象并返回同一指针；本用例中 pair
// 之后不再使用，所以「传值 + 返回新值」与 Go 的可观测输出等价。
// 这正是分类策略要证明的前提：只有不共享/不逃逸的指针才能这样降级。

#pragma once

#include <cstdint>
#include <iostream>

namespace value {

struct Counter {
  std::int64_t N;
};

struct Pair {
  std::int64_t Left;
  std::int64_t Right;
};

inline void bump(Counter& c, std::int64_t d) { c.N += d; }

inline Counter newCounter(std::int64_t start) { return Counter{start}; }

inline Pair movePair(Pair p, std::int64_t dx, std::int64_t dy) {
  p.Left += dx;
  p.Right += dy;
  return p;
}

inline std::int64_t sum(const Counter& c) { return c.N; }

// 与 g2c_main::go_main 同构，只是所有对象都在栈上、传递不增加计数。
inline void value_main() {
  Counter p{1};
  bump(p, 2);
  std::cerr << p.N << "\n";

  Counter q = newCounter(10);
  bump(q, 5);
  std::cerr << q.N << "\n";

  Pair pair{1, 2};
  Pair r = movePair(pair, 10, 5);
  std::cerr << r.Left << " " << r.Right << "\n";
  std::cerr << sum(p) << "\n";

  if (q.N > 10) {
    std::cerr << "big" << "\n";
  }
}

}  // namespace value
