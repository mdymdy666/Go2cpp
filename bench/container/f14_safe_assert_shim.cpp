/**
 * @file f14_safe_assert_shim.cpp
 * @brief F14 单文件直编/bench 的最小链接垫片（非 folly 完整移植）。
 *
 * folly 的 `F14Table.cpp` 依赖 `SafeAssert.cpp` 中的 `safe_assert_terminate<>`；
 * 而 `SafeAssert.cpp` 又拉入 `folly/detail/FileUtilDetail.h` → 文件/格式化/平台层
 * 一大串与本 benchmark 无关的依赖。bench 只测 `find`，断言路径不可达，故按
 * `folly/lang/SafeAssert.h:166` 的声明提供等价的 abort 实现，避免移植整个 folly 库。
 * 若将来把 F14 vendor 进 `third_party/folly/`，本文件随之进入构建。
 */
#include <folly/lang/SafeAssert.h>

#include <cstdio>
#include <cstdlib>

namespace folly {
namespace detail {

template <bool P>
[[noreturn]] FOLLY_COLD FOLLY_NOINLINE void safe_assert_terminate(
    safe_assert_arg const* arg, ...) noexcept {
  if (arg != nullptr) {
    std::fprintf(
        stderr, "folly safe_assert(%d) at %s:%u: %s\n", static_cast<int>(P), arg->file, arg->line,
        arg->expr != nullptr ? arg->expr : "");
  }
  std::abort();
}

// 显式实例化：F14 的 FOLLY_SAFE_DCHECK 在其它 TU 里以 <false> 调用，不实例化则无符号。
template void safe_assert_terminate<false>(safe_assert_arg const*, ...) noexcept;
template void safe_assert_terminate<true>(safe_assert_arg const*, ...) noexcept;

} // namespace detail
} // namespace folly
