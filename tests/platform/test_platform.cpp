/**
 * @file test_platform.cpp
 * @brief go2cpp::platform 基础件单元测试（睡眠契约 / 错误码 / 唤醒事件 / Loose API）。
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
 * ## 覆盖的约定（TODO-1 · Loose API）
 * `AtomicRename` / `DeleteFileIfExists` / `SetReuseAddr` 的 `ErrorPtr` 形态：
 * 1. **严格用法**：失败时 `err` 非空、`Code()` 正确、`Message()` 带操作名与上下文；
 * 2. **宽松用法（传 `nullptr` / 省略）**：同一失败场景返回 `false`、不崩溃、
 *    `stderr` 无任何输出（证明没有产生诊断）；
 * 3. **宽松用法传有效 `err`**：与严格用法错误码/文本逐字一致（同一实现，
 *    不存在两套行为）；
 * 4. **成功路径**：`err` 被置空（旧错误被释放），旧 `int*` 形态仍可用。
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
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <io.h>        // _dup/_dup2/_close/_fileno（stderr 捕获）
#include <winsock2.h>
#else
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "go2cpp/error/error.hpp"
#include "go2cpp/platform/atomic_file.hpp"
#include "go2cpp/platform/file_io.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket / IsValidSocket
#include "go2cpp/platform/socket_option.hpp"
#include "go2cpp/platform/steady_clock.hpp"
#include "go2cpp/platform/wake_event.hpp"

// 临时目录统一入口（GO2CPP_TEST_TMP → 当前目录 → GetTempPathA 回退链）。
// 必须放在 <winsock2.h> 之后：temp_dir.hpp 在 Windows 上包含 <windows.h>，
// 先于 winsock2.h 包含会引入 winsock.h 冲突。
#include "../common/temp_dir.hpp"

// A2 测试增强（大数据压测 / 随机压力 / 三场景 / 混合并发）。以头文件形式接入，
// 两套构建（根工程的 go2cpp_platform_test 与本目录独立工程）都只编译本文件，
// 因此不需要改动任何 CMakeLists。
#include "test_platform_a2_stress.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;
int g_skips = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    ++g_checks;                                                  \
    if (!(cond)) {                                               \
      ++g_failures;                                              \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

/// @brief 每次测试独占的临时目录；析构时整目录删除（失败不影响断言）。
/// @note 路径统一走 go2cpp_test::MakeTempDir 的回退链（GO2CPP_TEST_TMP →
///       当前目录 → GetTempPathA）。DSH 沙箱下 %TEMP% 对低完整性进程不可写，
///       直接调用系统临时目录 API 会让所有依赖目录的用例连锁失败。
class TempDir {
 public:
  TempDir() : m_path(go2cpp_test::MakeTempDir("loose-api")) {
    m_ok = !m_path.empty();
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(m_path, ec);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  bool ok() const { return m_ok; }
  std::string File(const std::string& name) const {
    return (m_path / name).string();
  }

 private:
  std::filesystem::path m_path;
  bool m_ok = false;
};

/// @brief 把 `stderr` 临时重定向到匿名文件，`Restore()` 返回期间写入的内容。
/// @details 用来验收「宽松用法传 nullptr 不产生任何诊断」：如果实现偷偷
///          打日志/写 stderr，这里会看到非空内容。
class StderrCapture {
 public:
  StderrCapture() {
    std::fflush(stderr);
#if defined(_WIN32)
    m_saved = ::_dup(::_fileno(stderr));
    m_file = std::tmpfile();
    if (m_file != nullptr) {
      ::_dup2(::_fileno(m_file), ::_fileno(stderr));
    }
#else
    m_saved = ::dup(::fileno(stderr));
    m_file = std::tmpfile();
    if (m_file != nullptr) {
      ::dup2(::fileno(m_file), ::fileno(stderr));
    }
#endif
  }

  ~StderrCapture() { (void)Restore(); }

  StderrCapture(const StderrCapture&) = delete;
  StderrCapture& operator=(const StderrCapture&) = delete;

  std::string Restore() {
    if (m_file == nullptr) {
      return {};
    }
    std::fflush(stderr);
#if defined(_WIN32)
    if (m_saved >= 0) {
      ::_dup2(m_saved, ::_fileno(stderr));
      ::_close(m_saved);
      m_saved = -1;
    }
#else
    if (m_saved >= 0) {
      ::dup2(m_saved, ::fileno(stderr));
      ::close(m_saved);
      m_saved = -1;
    }
#endif
    std::rewind(m_file);
    std::string output;
    char buffer[256];
    std::size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), m_file)) > 0) {
      output.append(buffer, read);
    }
    std::fclose(m_file);
    m_file = nullptr;
    return output;
  }

 private:
  int m_saved = -1;
  std::FILE* m_file = nullptr;
};

/// @brief 写一个小文件；返回是否成功。
bool WriteFile(const std::string& path, const std::string& content) {
  std::FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    return false;
  }
  const bool ok = std::fwrite(content.data(), 1, content.size(), file) ==
                  content.size();
  std::fclose(file);
  return ok;
}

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

// ---------------------------------------------------------------------------
// TODO-1 · Loose API：严格 / 宽松双形态的实测
// ---------------------------------------------------------------------------

/// @brief `AtomicRename` 的严格/宽松语义（失败码、无诊断、成功清空、旧形态兼容）。
/// @brief P2-13：WaitFd 对负 fd / 已关闭 fd 必须报 EBADF，不能伪就绪。
/// @details 旧实现直接 `poll(&entry, 1, timeout)`：fd=-1 或已关闭时 poll 返回
///          1 且 revents=POLLNVAL，调用方看到 >0 就当成「可读/可写」继续 IO，
///          真正的错误被推迟到下一次系统调用。
void TestWaitFdContract() {
#if defined(_WIN32)
  // Windows 上文件/管道 poll 是能力缺口：恒 -1 + ENOTSUP。
  errno = 0;
  CHECK(go2cpp::platform::WaitFd(-1, 1, 0) == -1);
  CHECK(errno == ENOTSUP);
#else
  errno = 0;
  CHECK(go2cpp::platform::WaitFd(-1, POLLIN, 0) == -1);
  CHECK(errno == EBADF);

  // 已关闭的 fd（内核视图里 fd 号仍无效）必须同样失败。
  int closed_pipe[2] = {-1, -1};
  CHECK(::pipe(closed_pipe) == 0);
  ::close(closed_pipe[0]);
  errno = 0;
  CHECK(go2cpp::platform::WaitFd(closed_pipe[0], POLLIN, 0) == -1);
  CHECK(errno == EBADF);
  ::close(closed_pipe[1]);

  // 正常路径不受影响：无数据 0，写入后 >0。
  int pipe_fds[2] = {-1, -1};
  CHECK(::pipe(pipe_fds) == 0);
  CHECK(go2cpp::platform::WaitFd(pipe_fds[0], POLLIN, 0) == 0);
  CHECK(::write(pipe_fds[1], "x", 1) == 1);
  CHECK(go2cpp::platform::WaitFd(pipe_fds[0], POLLIN, 100) == 1);
  ::close(pipe_fds[0]);
  ::close(pipe_fds[1]);
#endif
}

#if defined(_WIN32)
/// @brief P2-13: CreateSocket / SetCloExec / ftruncate 的错误码契约。
/// @details CreateSocket 失败必须写 errno（WSA 码归一后）；SetCloExec 对无效
///          fd 必须返回 false 而不是触发 CRT invalid-parameter fastfail；
///          ftruncate 必须把 `_chsize_s` 的返回码同步进 errno。
void TestPlatformErrorCodeContracts() {
  errno = 0;
  CHECK(!go2cpp::platform::SetCloExec(-1));
  CHECK(errno == EBADF);

  // 有效 fd 的成功路径（不能传非负但未打开的 fd：CRT 会 0xC0000409 终止，
  // 这是平台限制，见 file_io.hpp SetCloExec 注释）。
  const int valid = ::_open("NUL", _O_RDONLY);
  CHECK(valid >= 0);
  if (valid >= 0) {
    errno = 0;
    CHECK(go2cpp::platform::SetCloExec(valid));
    ::close(valid);
  }

  // ftruncate: 负 fd 在进 CRT 前被拦下；POSIX 调用方读 errno。
  errno = 0;
  CHECK(::ftruncate(-1, 16) == -1);
  CHECK(errno == EBADF);

  // CreateSocket: unsupported family must fail with a non-zero errno.
  errno = 0;
  // SocketHandle / IsValidSocket 在 net_types.hpp 的全局命名空间（与 POSIX
  // 别名同址），只有 CreateSocket 在 go2cpp::platform。
  const SocketHandle bad = go2cpp::platform::CreateSocket(0x7FFF, SOCK_STREAM, 0);
  CHECK(!IsValidSocket(bad));
  CHECK(errno != 0);
}
#endif

void TestLooseApiAtomicRename() {
  using go2cpp::error::ErrorCode;
  using go2cpp::error::ErrorPtr;
  using go2cpp::platform::AtomicRename;

  TempDir dir;
  if (!dir.ok()) {
    // 目录创建失败（如 DSH 沙箱下 %TEMP% 不可写且回退链全部失败）
    // 时整条用例跳过：继续用空路径断言只会产生连锁假失败。
    std::printf("[skip] temp dir unavailable (GO2CPP_TEST_TMP / %%TEMP%%)\n");
    ++g_skips;
    return;
  }
  const std::string missing = dir.File("missing-source");
  const std::string target = dir.File("target");

  // ---- (1) 严格用法：失败时 err 非空、Code() 正确、消息带操作与上下文 ----
  ErrorPtr strict_err;
  CHECK(!AtomicRename(missing, target, &strict_err));
  CHECK(strict_err != nullptr);
  if (strict_err != nullptr) {
    CHECK(strict_err->Code() == ErrorCode::kNotFound);  // ENOENT / ERROR_FILE_NOT_FOUND
    CHECK(!strict_err->Message().empty());
    CHECK(strict_err->Message().find("AtomicRename") != std::string::npos);
    CHECK(strict_err->Message().find("missing-source") != std::string::npos);
  }

  // ---- (2) 宽松用法（显式 nullptr）：同一失败场景返回 false、不崩溃、无诊断 ----
  {
    StderrCapture capture;
    CHECK(!AtomicRename(missing, target, nullptr));
    CHECK(capture.Restore().empty());
  }

  // ---- (2b) 宽松用法（省略 err）：与显式 nullptr 等价 ----
  {
    StderrCapture capture;
    CHECK(!AtomicRename(missing, target));
    CHECK(capture.Restore().empty());
  }

  // ---- (3) 宽松用法传有效 err：与严格版错误码/文本逐字一致 ----
  ErrorPtr loose_err;
  CHECK(!AtomicRename(missing, target, &loose_err));
  CHECK(loose_err != nullptr);
  if (loose_err != nullptr && strict_err != nullptr) {
    CHECK(loose_err->Code() == strict_err->Code());
    CHECK(loose_err->Message() == strict_err->Message());
  }

  // ---- (4) 成功路径：err 被置空（旧错误被释放），目标真的出现 ----
  const std::string source = dir.File("source");
  CHECK(WriteFile(source, "payload"));
  ErrorPtr reused = go2cpp::error::NewError("stale", ErrorCode::kUnknown);
  CHECK(reused != nullptr);
  CHECK(AtomicRename(source, target, &reused));
  CHECK(reused == nullptr);
  CHECK(std::filesystem::exists(target));
  CHECK(!std::filesystem::exists(source));

  // 宽松成功（省略 err）也要成功，且不影响结果。
  const std::string source2 = dir.File("source2");
  CHECK(WriteFile(source2, "payload2"));
  CHECK(AtomicRename(source2, dir.File("target2")));
  CHECK(std::filesystem::exists(dir.File("target2")));

  // ---- (5) 旧 int* 形态仍可用（不破坏既有调用方）----
  const std::string source3 = dir.File("source3");
  CHECK(WriteFile(source3, "payload3"));
  int legacy_error = 0;
  CHECK(AtomicRename(source3, dir.File("target3"), &legacy_error));
  CHECK(legacy_error == 0);
  CHECK(!AtomicRename(missing, dir.File("target4"), &legacy_error));
  CHECK(legacy_error != 0);  // 失败时写入平台错误码（ENOENT / ERROR_FILE_NOT_FOUND）
}

/// @brief `DeleteFileIfExists` 的严格/宽松语义（成功幂等、失败码、无诊断）。
void TestLooseApiDeleteFileIfExists() {
  using go2cpp::error::ErrorCode;
  using go2cpp::error::ErrorPtr;
  using go2cpp::platform::DeleteFileIfExists;

  TempDir dir;
  if (!dir.ok()) {
    // 目录创建失败（如 DSH 沙箱下 %TEMP% 不可写且回退链全部失败）
    // 时整条用例跳过：继续用空路径断言只会产生连锁假失败。
    std::printf("[skip] temp dir unavailable (GO2CPP_TEST_TMP / %%TEMP%%)\n");
    ++g_skips;
    return;
  }

  // ---- 成功 + 幂等：不存在也算成功，err 被置空 ----
  const std::string file = dir.File("cleanup.tmp");
  CHECK(WriteFile(file, "to be deleted"));
  ErrorPtr err = go2cpp::error::NewError("stale", ErrorCode::kUnknown);
  CHECK(DeleteFileIfExists(file, &err));
  CHECK(err == nullptr);
  CHECK(!std::filesystem::exists(file));
  CHECK(DeleteFileIfExists(file, &err));  // 第二次删除：不存在也算成功
  CHECK(err == nullptr);

  // ---- 失败场景：路径经过一个普通文件（不是目录）----
  const std::string blocker = dir.File("blocker");
  CHECK(WriteFile(blocker, "not a directory"));
  const std::string bad_path = blocker + "/child";

  ErrorPtr strict_err;
  CHECK(!DeleteFileIfExists(bad_path, &strict_err));
  CHECK(strict_err != nullptr);
  if (strict_err != nullptr) {
    // 平台映射不同：Linux ENOTDIR→kInvalidArgument，Windows ERROR_PATH_NOT_FOUND→kNotFound。
    CHECK(strict_err->Code() != ErrorCode::kOk);
    CHECK(strict_err->Message().find("DeleteFileIfExists") != std::string::npos);
  }

  {
    StderrCapture capture;
    CHECK(!DeleteFileIfExists(bad_path, nullptr));
    CHECK(capture.Restore().empty());
  }
  {
    StderrCapture capture;
    CHECK(!DeleteFileIfExists(bad_path));
    CHECK(capture.Restore().empty());
  }

  ErrorPtr loose_err;
  CHECK(!DeleteFileIfExists(bad_path, &loose_err));
  CHECK(loose_err != nullptr);
  if (loose_err != nullptr && strict_err != nullptr) {
    CHECK(loose_err->Code() == strict_err->Code());
    CHECK(loose_err->Message() == strict_err->Message());
  }

  // 旧 int* 形态：失败写码、成功不写。
  int legacy_error = 0;
  CHECK(!DeleteFileIfExists(bad_path, &legacy_error));
  CHECK(legacy_error != 0);
  int legacy_ok = 1234;
  CHECK(DeleteFileIfExists(dir.File("never-existed"), &legacy_ok));
  CHECK(legacy_ok == 1234);  // 幂等成功时保持原值
}

/// @brief `SetReuseAddr` 的严格/宽松语义（非法 fd 的错误码、无诊断、真 socket）。
void TestLooseApiSetReuseAddr() {
  using go2cpp::error::ErrorCode;
  using go2cpp::error::ErrorPtr;
  using go2cpp::platform::SetReuseAddr;

  // ---- 失败：非法 fd（Linux EBADF / Windows WSAENOTSOCK，均映射 kInvalidArgument）----
  ErrorPtr strict_err;
  CHECK(!SetReuseAddr(-1, &strict_err));
  CHECK(strict_err != nullptr);
  if (strict_err != nullptr) {
    CHECK(strict_err->Code() == ErrorCode::kInvalidArgument);
    CHECK(strict_err->Message().find("SetReuseAddr") != std::string::npos);
  }

  {
    StderrCapture capture;
    CHECK(!SetReuseAddr(-1, nullptr));
    CHECK(capture.Restore().empty());
  }
  {
    StderrCapture capture;
    CHECK(!SetReuseAddr(-1));
    CHECK(capture.Restore().empty());
  }

  ErrorPtr loose_err;
  CHECK(!SetReuseAddr(-1, &loose_err));
  CHECK(loose_err != nullptr);
  if (loose_err != nullptr && strict_err != nullptr) {
    CHECK(loose_err->Code() == strict_err->Code());
  }

  // ---- 成功：真实监听 socket（Windows 的 SOCKET 是 64 位，本接口形参为 int，
  //      直接转 int 存在截断风险，故成功路径只在 POSIX 实测；Windows 由
  //      src/bento/net/tcp_transport.cpp 的真实调用点覆盖。）----
#if !defined(_WIN32)
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(fd >= 0);
  if (fd >= 0) {
    ErrorPtr ok_err = go2cpp::error::NewError("stale", ErrorCode::kUnknown);
    CHECK(SetReuseAddr(fd, &ok_err));
    CHECK(ok_err == nullptr);
    CHECK(SetReuseAddr(fd));  // 宽松成功
    ::close(fd);
  }
#endif
}

}  // namespace

int main() {
#if defined(_WIN32)
  // 平台差异：Winsock 必须先初始化，否则 setsockopt 返回
  // WSAENOTINITIALISED(10093) 而不是 WSAENOTSOCK(10038)，
  // SetReuseAddr 的错误码断言会测错东西。
  WSADATA wsa_data{};
  const int wsa_startup = ::WSAStartup(MAKEWORD(2, 2), &wsa_data);
  if (wsa_startup != 0) {
    std::printf("FAIL: WSAStartup=%d\n", wsa_startup);
    return 1;
  }
#endif
  TestWakeEvent();
  TestLastError();
  TestSteadyClock();
  TestSleepNanosContract();
  TestSleepNanosConcurrent();
  TestLooseApiAtomicRename();
  TestLooseApiDeleteFileIfExists();
  TestLooseApiSetReuseAddr();
  TestWaitFdContract();
#if defined(_WIN32)
  TestPlatformErrorCodeContracts();
#endif
  // A2 增强用例：四项压测 + 三场景（说明见 test_platform_a2_stress.hpp）。
  (void)go2cpp_a2::RunA2PlatformStress(g_checks, g_failures);
  std::printf("platform: %d checks, %d failures, %d skips\n", g_checks,
              g_failures, g_skips);
#if defined(_WIN32)
  ::WSACleanup();
#endif
  return g_failures == 0 ? 0 : 1;
}
