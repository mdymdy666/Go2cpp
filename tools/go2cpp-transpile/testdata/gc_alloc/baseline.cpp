// 分配计数基线：与 -gc-model 生成的程序使用完全相同的标准库头，
// 但不做任何业务分配。用来扣除 iostream/string 静态初始化的固定开销，
// 差值才是「业务对象分配」次数。

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

int main() {
  std::cerr << "baseline\n";
  return 0;
}
