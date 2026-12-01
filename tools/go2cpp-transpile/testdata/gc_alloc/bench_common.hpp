// 吞吐对照的公共计时器。
//
// 设计要点：
//   - 两个版本都通过 volatile 函数指针间接调用，避免编译器把被测函数
//     内联进计时循环，导致两边内联程度不同；
//   - std::cerr 重定向到空 streambuf：两边都保留与 Go 源相同的 println
//     调用次数，但不产生终端 I/O（终端写入会主导耗时，掩盖所有权差异）；
//   - 每轮输出一行 "<label> <round> <ns_per_op>"，由 gc_perf.sh 取中位。

#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <streambuf>

namespace gcbench {

class NullBuf : public std::streambuf {
 protected:
  int overflow(int c) override { return c; }
  std::streamsize xsputn(const char*, std::streamsize n) override { return n; }
};

inline void silence_cerr() {
  static NullBuf buf;
  std::cerr.rdbuf(&buf);
}

inline double now_ns() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double, std::nano>(clock::now().time_since_epoch()).count();
}

// 预热后跑 rounds 轮，每轮 iters 次 f()，逐轮打印 ns/op。
template <typename F>
inline void run(const char* label, long iters, int rounds, F&& f) {
  for (long i = 0; i < 2000; ++i) {
    f();
  }
  for (int r = 0; r < rounds; ++r) {
    const double t0 = now_ns();
    for (long i = 0; i < iters; ++i) {
      f();
    }
    const double t1 = now_ns();
    std::printf("%s %d %.4f\n", label, r, (t1 - t0) / static_cast<double>(iters));
  }
}

}  // namespace gcbench
