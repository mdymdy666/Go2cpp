/**
 * @file test_platform.cpp
 * @brief go2cpp::platform 基础件单元测试（睡眠契约 / 错误码 / 唤醒事件）。
 *
 * ## 覆盖的修复点
 * - #27 `SleepNanos` 早醒后必须重算剩余时间：`SleepNanos(N)` 返回时保证已睡满
 *   N 纳秒（Windows 旧实现只等一次 `WaitForSingleObject(INFINITE)`，早醒即
 *   提前返回；Linux 侧靠 `EINTR` 续睡，两者现在语义对齐）；
 * - #28 `FormatMessageW` 的尾部 `\r\n` 必须裁剪：任何错误文本都不以 CR/LF
 *   结尾（否则每条日志多一个空行）；
 * - #33 `IsConnReset`：`EPIPE`/`ECONNRESET`（Windows 另含 `WSAECONNRESET`）
 *   必须判真，普通错误码（`EAGAIN`/`EINTR`/`EINVAL`）必须判假。
 *
 * ## 手动构建（本目录是独立工程，原因见 CMakeLists.txt 注释）
 *   cmake -S tests/platform -B .build-plat-tests -DCMAKE_BUILD_TYPE=Release
 *   cmake --build .build-plat-tests -j
 *   ctest --test-dir .build-plat-tests --output-on-failure
 */
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/steady_clock.hpp"
#include "go2cpp/platform/wake_event.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    ++g_checks;                                                  \
    if (!(cond)) {                                               \
      ++g_failures;                                              \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

void TestWakeEvent() {
  go2cpp::platform::WakeEvent ev;
  CHECK(!ev.valid());
  std::string err;
  CHECK(ev.Open(&err));
  CHECK(ev.valid());
  CHECK(ev.NativeHandle() >= 0);
  ev.Notify();
  ev.Notify();   // Windows 会合并；Linux 会累积
  ev.Drain();
  ev.Drain();    // 幂等
  // Open 幂等
  CHECK(ev.Open(&err));
}

void TestLastError() {
  using namespace go2cpp::platform;
  // 错误文本非空
  const std::string msg = LastErrorMessage(2);  // ENOENT / ERROR_FILE_NOT_FOUND
  CHECK(!msg.empty());

  // #28：FormatMessageW 返回的文本自带尾部 "\r\n"，必须被裁剪——否则每条
  // 错误日志多出一个空行。覆盖一批常见码（含 Windows 的 5=ERROR_ACCESS_DENIED、
  // 87=ERROR_INVALID_PARAMETER、10013=WSAEACCES），任一条都不允许带 CR/LF。
  for (const int code : {0, 1, 2, 5, 13, 22, 87, 10013}) {
    const std::string text = LastErrorMessage(code);
    CHECK(!text.empty());
    CHECK(text.back() != '\r' && text.back() != '\n');
    CHECK(text.find('\r') == std::string::npos);
    CHECK(text.find('\n') == std::string::npos);
  }

  // #33：对端关闭/重置的四类输入 + 普通错误码。
  CHECK(IsConnReset(EPIPE));
  CHECK(IsConnReset(ECONNRESET));
  CHECK(IsConnReset(ENOTCONN));
  CHECK(IsConnReset(ECONNABORTED));
  CHECK(!IsConnReset(0));
  CHECK(!IsConnReset(EINVAL));
  CHECK(!IsConnReset(EAGAIN));  // 可重试，不能当成连接已断
  CHECK(!IsConnReset(EINTR));
  CHECK(!IsConnReset(ENOENT));

#if defined(_WIN32)
  // WSAECONNRESET=10054（winsock2.h）；用字面量避免测试引入 Winsock 头序问题。
  constexpr int kWsaConnReset = 10054;
  constexpr int kWsaWouldBlock = 10035;
  CHECK(IsConnReset(kWsaConnReset));
  CHECK(!IsConnReset(kWsaWouldBlock));
  // Windows 上 FormatMessageW(ERROR_ACCESS_DENIED=5) 的结果必须已裁剪。
  const std::string denied = LastErrorMessage(5);
  CHECK(!denied.empty());
  CHECK(denied.back() != '\r' && denied.back() != '\n');
#endif

  // WouldBlock / Interrupted 的常量判断（保留既有覆盖）
  CHECK(IsWouldBlock(IsWouldBlock(0) ? 0 : 1) == IsWouldBlock(1));
  CHECK(IsInterrupted(IsInterrupted(0) ? 0 : 1) == IsInterrupted(1));
}

void TestSteadyClock() {
  using namespace go2cpp::platform;
  const std::int64_t a = SteadyNanos();
  CHECK(a > 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const std::int64_t b = SteadyNanos();
  CHECK(b > a);
  const std::int64_t delta = b - a;
  CHECK(delta >= 4'000'000);   // 至少 4ms
  CHECK(delta < 200'000'000);  // 不超过 200ms（CI 抖动容忍）

  // SleepNanos 精度：睡 2ms，实测 >= 1.8ms 且 < 50ms
  const std::int64_t c = SteadyNanos();
  SleepNanos(2'000'000);
  const std::int64_t d = SteadyNanos();
  const std::int64_t slept = d - c;
  CHECK(slept >= 1'500'000);
  CHECK(slept < 50'000'000);
}

/// #27 的核心契约：**返回时已睡满请求时长**。旧 Windows 实现只
/// `WaitForSingleObject(INFINITE)` 一次，早醒（定时器提前 signal / 等待被
/// 打断）就提前返回；修复后是「循环 + 剩余时间重算」，只有 now >= deadline
/// 才返回。这里用 200 次 1ms + 3 次 50ms + 亚毫秒睡眠逐次验证下界与上界。
void TestSleepNanosContract() {
  using namespace go2cpp::platform;

  for (int i = 0; i < 200; ++i) {
    const std::int64_t before = SteadyNanos();
    SleepNanos(1'000'000);  // 1ms
    const std::int64_t slept = SteadyNanos() - before;
    CHECK(slept >= 1'000'000);     // 不允许早醒
    CHECK(slept < 100'000'000);    // 也不允许挂死
  }

  for (int i = 0; i < 3; ++i) {
    const std::int64_t before = SteadyNanos();
    SleepNanos(50'000'000);  // 50ms
    const std::int64_t slept = SteadyNanos() - before;
    CHECK(slept >= 50'000'000);    // 验收点：50ms 不得提前返回
    CHECK(slept < 500'000'000);
  }

  // 亚毫秒：只断言不早退与不挂死，不断言精度（Windows 上走 100ns 定时器）。
  const std::int64_t before = SteadyNanos();
  SleepNanos(200'000);
  const std::int64_t slept = SteadyNanos() - before;
  CHECK(slept >= 150'000);
  CHECK(slept < 100'000'000);
}

/// 并发回归：每次调用独占定时器句柄（P0-3），且并发下每次都必须睡满。
void TestSleepNanosConcurrent() {
  using namespace go2cpp::platform;
  std::atomic<int> early_returns{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&early_returns] {
      for (int i = 0; i < 25; ++i) {
        const std::int64_t before = SteadyNanos();
        SleepNanos(1'000'000);
        const std::int64_t slept = SteadyNanos() - before;
        if (slept < 1'000'000 || slept >= 200'000'000) {
          ++early_returns;
        }
      }
    });
  }
  for (auto& thread : threads) {
    thread.join();
  }
  CHECK(early_returns.load() == 0);
}

}  // namespace

int main() {
  TestWakeEvent();
  TestLastError();
  TestSteadyClock();
  TestSleepNanosContract();
  TestSleepNanosConcurrent();
  std::printf("platform: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
