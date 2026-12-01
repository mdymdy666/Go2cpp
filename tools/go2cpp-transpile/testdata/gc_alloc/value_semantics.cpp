// 手写值语义版的独立可执行入口：输出应与 gc_ptrs 的 Go/C++ 产物逐字节一致。

#include "value_core.hpp"

int main() {
  value::value_main();
  return 0;
}
