// LSan 负向对照：手工构造 shared_ptr 引用计数环（绕过 -gc-model 的
// 生成期环检测），用来实测「RC 环 + LeakSanitizer」到底会不会报。
//
// 预期（很多人的直觉）：环内对象互相持有，引用计数不为零，析构不触发，
//   LSan 也许因为「仍然可达」而不报。
// 实际：a/b 是栈上的 shared_ptr 局部变量，main 返回后这两个根消失，
//   整个环变成不可达块；LSan 的判定依据是「不可达」，因此会报 2 个 leak。
//
// 编译：g++ -std=c++20 -g -fsanitize=address,leak cycle_leak.cpp -o cycle_leak

#include <cstdio>
#include <memory>

struct Node {
  std::shared_ptr<Node> next;
  int val;
};

int main() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  a->next = b;  // a 持有 b
  b->next = a;  // b 持有 a：环形成，计数 2
  a->val = 1;
  b->val = 2;
  std::printf("cycle a=%d b=%d\n", a->val, b->val);
  return 0;  // a/b 析构后环内计数仍为 1，两个对象都不释放
}
