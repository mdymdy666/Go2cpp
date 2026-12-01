// 吞吐对照 (a)：-gc-model 生成的 shared_ptr 版本。
//
// 把生成的 gc_model.cpp 直接 include 进来；它自带 int main()，这里先用
// 宏把那个 main 改名，再定义本文件的计时 main。go_main() 每次调用都完整
// 执行一遍 gc_ptrs 的逻辑（3 次 make_shared + 5 次 println）。
//
// 编译：g++ -std=c++20 -O2 -I<gen-dir> bench_shared.cpp -o bench_shared

#include "bench_common.hpp"

#define main gc_generated_main
#include "gc_model.cpp"
#undef main

int main(int argc, char** argv) {
  const long iters = argc > 1 ? std::atol(argv[1]) : 200000;
  const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;

  gcbench::silence_cerr();

  // volatile 函数指针：阻止内联，保证两边调用成本一致。
  void (*volatile fn)() = &g2c_main::go_main;
  gcbench::run("shared_ptr", iters, rounds, [&] { fn(); });
  return 0;
}
