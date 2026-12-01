// 吞吐对照 (b)：手写值语义版本（栈对象 + 值传递，零 RC）。
//
// 逻辑与 bench_shared.cpp 中的 go_main 一一对应，调用与计时方式完全相同。
//
// 编译：g++ -std=c++20 -O2 bench_value.cpp -o bench_value

#include "bench_common.hpp"
#include "value_core.hpp"

int main(int argc, char** argv) {
  const long iters = argc > 1 ? std::atol(argv[1]) : 200000;
  const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;

  gcbench::silence_cerr();

  void (*volatile fn)() = &value::value_main;
  gcbench::run("value", iters, rounds, [&] { fn(); });
  return 0;
}
