// 全局 operator new/delete 计数桩（Go2Cpp GC 证据线 B·阶段 2）。
//
// 目的：给 -gc-model 生成的 shared_ptr 程序与手写值语义程序提供
// 「一次完整运行发生多少次堆分配」的可复跑数字。
//
// 为什么替换 operator new 而不是 malloc hook：
//   - glibc 2.34 起 __malloc_hook / __free_hook 已被移除（本机 Ubuntu 24.04
//     + glibc 2.39 根本没有这两个符号），malloc hook 路线不可用；
//   - operator new 是 C++ 标准替换点，只覆盖 C++ 分配，不误计 glibc 内部
//     （stdio/locale/线程栈）的 malloc，语义上正好对应「C++ 对象分配」；
//   - 不需要 LD_PRELOAD、不需要 dlsym(RTLD_NEXT)，静态链接即可复跑。
//
// 链接方式：作为独立 TU 与待测程序一起编译，例如
//   g++ -std=c++20 -O2 prog.cpp new_counter.cpp -o prog
// 程序退出时（destructor 属性）向 stderr 打印一行：
//   [gc_alloc] new=<次数> new_bytes=<字节> delete=<次数>
//
// 限制：不能与 -fsanitize=address/leak 同时链接（sanitizer 接管同一组
// 符号，重复定义会链接失败）；ASan/LSan 构建不要带本文件。

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace {

std::size_t g_new_calls = 0;
std::size_t g_new_bytes = 0;
std::size_t g_delete_calls = 0;

void* gc_alloc(std::size_t n) {
  ++g_new_calls;
  g_new_bytes += n;
  return std::malloc(n == 0 ? 1 : n);
}

void* gc_alloc_aligned(std::size_t n, std::size_t align) {
  ++g_new_calls;
  g_new_bytes += n;
  const std::size_t rounded = (n == 0) ? align : ((n + align - 1) / align) * align;
  return std::aligned_alloc(align, rounded);
}

void gc_free(void* p) {
  if (p != nullptr) {
    ++g_delete_calls;
  }
  std::free(p);
}

void gc_alloc_report() {
  // 先取快照再打印：fprintf 首次使用 stderr 缓冲时自身可能分配，
  // 但那发生在业务代码结束之后，不应污染计数。
  const std::size_t calls = g_new_calls;
  const std::size_t bytes = g_new_bytes;
  const std::size_t dels = g_delete_calls;
  std::fprintf(stderr, "[gc_alloc] new=%zu new_bytes=%zu delete=%zu\n", calls, bytes, dels);
}

}  // namespace

void* operator new(std::size_t n) {
  if (void* p = gc_alloc(n)) return p;
  throw std::bad_alloc();
}

void* operator new[](std::size_t n) {
  if (void* p = gc_alloc(n)) return p;
  throw std::bad_alloc();
}

void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return gc_alloc(n); }

void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return gc_alloc(n); }

void* operator new(std::size_t n, std::align_val_t a) {
  if (void* p = gc_alloc_aligned(n, static_cast<std::size_t>(a))) return p;
  throw std::bad_alloc();
}

void* operator new[](std::size_t n, std::align_val_t a) {
  if (void* p = gc_alloc_aligned(n, static_cast<std::size_t>(a))) return p;
  throw std::bad_alloc();
}

void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return gc_alloc_aligned(n, static_cast<std::size_t>(a));
}

void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return gc_alloc_aligned(n, static_cast<std::size_t>(a));
}

void operator delete(void* p) noexcept { gc_free(p); }

void operator delete[](void* p) noexcept { gc_free(p); }

void operator delete(void* p, std::size_t) noexcept { gc_free(p); }

void operator delete[](void* p, std::size_t) noexcept { gc_free(p); }

void operator delete(void* p, const std::nothrow_t&) noexcept { gc_free(p); }

void operator delete[](void* p, const std::nothrow_t&) noexcept { gc_free(p); }

void operator delete(void* p, std::align_val_t) noexcept { gc_free(p); }

void operator delete[](void* p, std::align_val_t) noexcept { gc_free(p); }

void operator delete(void* p, std::size_t, std::align_val_t) noexcept { gc_free(p); }

void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { gc_free(p); }

// 程序退出时输出计数（main 返回、静态析构附近执行）。
__attribute__((destructor)) void gc_alloc_dtor() { gc_alloc_report(); }
