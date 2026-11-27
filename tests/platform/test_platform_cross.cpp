/**
 * @file test_platform_cross.cpp
 * @brief Cross-platform semantic tests for go2cpp::platform (second suite).
 *
 * ## Why this file exists
 * tests/platform/test_platform.cpp covers the Loose API *shape* (strict vs
 * lenient calls) and the SleepNanos/Sleep-CR-LF/IsConnReset fixes. It does not
 * cover the platform *semantics* that the rest of the project depends on:
 *
 * 1. WakeEvent: eventfd (Linux, counter, accumulates) vs CreateEventW
 *    (Windows, auto-reset, coalesces) -- plus the hard boundary that the
 *    Windows HANDLE can NOT be fed to WSAPoll (io_backend_wsa_poll depends on
 *    WaitForSingleObject instead).
 * 2. futex (Windows only): lost-wakeup semantics ("wake before wait" must NOT
 *    be remembered), timeout accuracy, generation-word wrap, and the
 *    Windows 7 fallback loop (detail::FutexSpinWait).
 * 3. atomic_file: AtomicRename retry loop for a read-only destination
 *    (10 x 100 ms), DeleteFileIfExists "parent path is a regular file", and
 *    cross-volume renames (Windows refuses with ERROR_NOT_SAME_DEVICE because
 *    MOVEFILE_COPY_ALLOWED is intentionally NOT set; POSIX returns EXDEV).
 * 4. steady_clock: 100k consecutive samples must be non-decreasing, and
 *    SleepNanos must never return early.
 * 5. socket_option: Windows uses SO_EXCLUSIVEADDRUSE (a second bind on the
 *    same port must fail -- the port-hijack regression), Linux uses
 *    SO_REUSEADDR; both map a non-socket fd to kInvalidArgument.
 *
 * The same source file builds and runs on Linux and Windows. Platform
 * differences are handled with `#if defined(_WIN32)` *inside* the tests; no
 * whole test is excluded. When a capability genuinely does not exist, the
 * test asserts an explicit error instead of skipping.
 *
 * NOTE: this file is intentionally pure ASCII (no BOM, no non-ASCII bytes).
 * MSVC on a 936 code page parses byte sequences in comments as GBK and can
 * swallow the following line, which historically broke external "C" blocks.
 */
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "go2cpp/error/error.hpp"
#include "go2cpp/platform/atomic_file.hpp"
// net_types.hpp must come before any other Windows header: it includes
// winsock2.h before windows.h and undoes the Yield/RotateLeft/SendMessage
// macros that would otherwise break this file.
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/socket_option.hpp"
#include "go2cpp/platform/steady_clock.hpp"
#include "go2cpp/platform/wake_event.hpp"
#include "go2cpp/platform/dirent_compat.hpp"
#include "go2cpp/platform/file_io.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/socket_compat.hpp"

// 临时目录统一入口（GO2CPP_TEST_TMP → 当前目录 → GetTempPathA 回退链）。
// 必须在 net_types.hpp 之后：temp_dir.hpp 在 Windows 上包含 <windows.h>，
// 先于 winsock2.h 包含会引入 winsock.h 冲突。
#include "../common/temp_dir.hpp"

#include <algorithm>
#include <climits>
#include <stdexcept>

#if defined(_WIN32)
#include "go2cpp/platform/futex.hpp"
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace {

int g_checks = 0;
int g_failures = 0;
int g_skips = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_failures;                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
    }                                                                   \
  } while (0)

/// Monotonic nanoseconds; only differences are meaningful.
std::int64_t NowNanos() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::int64_t ElapsedMs(std::int64_t start_ns) {
  return (NowNanos() - start_ns) / 1000000;
}

/// Per-test temporary directory; removed on destruction (best effort).
/// Uses go2cpp_test::MakeTempDir so the fallback chain (GO2CPP_TEST_TMP ->
/// current directory -> GetTempPathA) applies on Windows; a raw
/// the raw system temp-directory API fails under the DSH low-integrity sandbox because
/// %TEMP% is not writable for low-IL processes.
class TempDir {
 public:
  TempDir() : m_path(go2cpp_test::MakeTempDir("platform-cross")) {
    m_ok = !m_path.empty() && std::filesystem::is_directory(m_path);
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
  const std::filesystem::path& path() const { return m_path; }

 private:
  std::filesystem::path m_path;
  bool m_ok = false;
};

/// 创建临时目录失败时跳过整条用例：不把空路径继续喂给断言，
/// skip 单独计数且不影响进程退出码。
#define SKIP_IF_NO_TEMP_DIR(dir)                                    \
  TempDir dir;                                                      \
  if (!dir.ok()) {                                                  \
    std::printf("[skip] %s: temp dir unavailable\n", __func__);     \
    ++g_skips;                                                      \
    return;                                                         \
  }

bool WriteAll(const std::string& path, const std::string& content) {
  std::FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) return false;
  const std::size_t written = std::fwrite(content.data(), 1, content.size(), file);
  const bool ok = written == content.size();
  std::fclose(file);
  return ok;
}

std::string ReadAll(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return {};
  std::string output;
  char buffer[256];
  std::size_t got = 0;
  while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    output.append(buffer, got);
  }
  std::fclose(file);
  return output;
}

#if defined(_WIN32)

std::wstring Utf8ToWide(const std::string& text) {
  if (text.empty()) return {};
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring output(static_cast<std::size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        output.data(), needed);
  return output;
}

std::string WideToUtf8(const std::wstring& text) {
  if (text.empty()) return {};
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
      nullptr);
  if (needed <= 0) return {};
  std::string output(static_cast<std::size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        output.data(), needed, nullptr, nullptr);
  return output;
}

std::wstring VolumeRootOf(const std::wstring& path) {
  wchar_t buffer[MAX_PATH]{};
  if (::GetVolumePathNameW(path.c_str(), buffer, MAX_PATH) == 0) {
    return {};
  }
  return std::wstring(buffer);
}

/// @return writable root on a volume different from `current_path`, or empty.
/// @note The DSH file sandbox on this machine only permits writes under TMP;
///       every other root returns ERROR_ACCESS_DENIED. An empty result is a
///       *test environment* limitation, not a library failure, so the caller
///       checks the explicit-error contract through an unreachable volume.
std::string FindWritableOtherVolume(const std::string& current_path) {
  const std::wstring current_volume = VolumeRootOf(Utf8ToWide(current_path));
  if (current_volume.empty()) return {};
  const DWORD drives = ::GetLogicalDrives();
  for (int index = 0; index < 26; ++index) {
    if ((drives & (1u << index)) == 0) continue;
    std::wstring root;
    root.push_back(static_cast<wchar_t>(L'A' + index));
    root += L":\\";
    if (VolumeRootOf(root) == current_volume) continue;
    const std::wstring probe = root + L"g2c_volume_probe.txt";
    std::FILE* file = std::fopen(WideToUtf8(probe).c_str(), "wb");
    if (file == nullptr) continue;
    std::fclose(file);
    ::_wremove(probe.c_str());
    return WideToUtf8(root);
  }
  return {};
}

#endif  // _WIN32

// ---------------------------------------------------------------------------
// 1. WakeEvent semantics
// ---------------------------------------------------------------------------

void TestWakeEventLifecycle() {
  go2cpp::platform::WakeEvent event;
  CHECK(!event.valid());
  CHECK(event.NativeHandle() == -1);
  // Notify/Drain before Open must be silent no-ops (no crash, no side effect).
  event.Notify();
  event.Drain();
  CHECK(event.NativeHandle() == -1);

  std::string error;
  CHECK(event.Open(&error));
  CHECK(event.valid());
  const std::intptr_t handle = event.NativeHandle();
  CHECK(handle != -1);
  // Open is idempotent and must not replace the handle.
  CHECK(event.Open(&error));
  CHECK(event.NativeHandle() == handle);
}

void TestWakeEventCoalescing() {
  go2cpp::platform::WakeEvent event;
  std::string error;
  CHECK(event.Open(&error));
  const std::intptr_t handle = event.NativeHandle();
  CHECK(handle != -1);

  event.Notify();
  event.Notify();
  event.Notify();

#if defined(_WIN32)
  // CreateEventW(bManualReset=FALSE): three SetEvent calls collapse into ONE
  // signal; the first wait consumes it and the second one must time out.
  const HANDLE win_handle = reinterpret_cast<HANDLE>(handle);
  CHECK(::WaitForSingleObject(win_handle, 0) == WAIT_OBJECT_0);
  CHECK(::WaitForSingleObject(win_handle, 0) == WAIT_TIMEOUT);
#else
  // eventfd: the counter accumulates. One read drains all three.
  const int fd = static_cast<int>(handle);
  std::uint64_t value = 0;
  const ssize_t got = ::read(fd, &value, sizeof(value));
  CHECK(got == static_cast<ssize_t>(sizeof(value)));
  CHECK(value == 3);
  struct pollfd descriptor{fd, POLLIN, 0};
  CHECK(::poll(&descriptor, 1, 0) == 0);
#endif
}

void TestWakeEventTimeout() {
  go2cpp::platform::WakeEvent event;
  std::string error;
  CHECK(event.Open(&error));
  const std::intptr_t handle = event.NativeHandle();
  CHECK(handle != -1);

#if defined(_WIN32)
  const HANDLE win_handle = reinterpret_cast<HANDLE>(handle);
  std::int64_t start = NowNanos();
  CHECK(::WaitForSingleObject(win_handle, 50) == WAIT_TIMEOUT);
  const std::int64_t waited = ElapsedMs(start);
  CHECK(waited >= 45);
  CHECK(waited < 1000);

  event.Notify();
  start = NowNanos();
  CHECK(::WaitForSingleObject(win_handle, 1000) == WAIT_OBJECT_0);
  CHECK(ElapsedMs(start) < 500);
#else
  const int fd = static_cast<int>(handle);
  struct pollfd descriptor{fd, POLLIN, 0};
  std::int64_t start = NowNanos();
  CHECK(::poll(&descriptor, 1, 50) == 0);
  const std::int64_t waited = ElapsedMs(start);
  CHECK(waited >= 45);
  CHECK(waited < 1000);

  event.Notify();
  struct pollfd ready{fd, POLLIN, 0};
  start = NowNanos();
  CHECK(::poll(&ready, 1, 1000) == 1);
  CHECK(ElapsedMs(start) < 500);
#endif
}

void TestWakeEventCrossThread() {
  go2cpp::platform::WakeEvent event;
  std::string error;
  CHECK(event.Open(&error));
  const std::intptr_t handle = event.NativeHandle();
  CHECK(handle != -1);

  std::atomic<bool> woken{false};
  std::atomic<std::int64_t> elapsed_ms{0};

  std::thread waiter([&]() {
    const std::int64_t start = NowNanos();
#if defined(_WIN32)
    const DWORD result =
        ::WaitForSingleObject(reinterpret_cast<HANDLE>(handle), 5000);
    woken.store(result == WAIT_OBJECT_0);
#else
    struct pollfd descriptor{static_cast<int>(handle), POLLIN, 0};
    woken.store(::poll(&descriptor, 1, 5000) == 1);
#endif
    elapsed_ms.store(ElapsedMs(start));
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  event.Notify();
  waiter.join();

  CHECK(woken.load());
  CHECK(elapsed_ms.load() >= 40);
  CHECK(elapsed_ms.load() < 2000);
}

void TestWakeEventNativeHandleAbility() {
  go2cpp::platform::WakeEvent event;
  std::string error;
  CHECK(event.Open(&error));
  const std::intptr_t handle = event.NativeHandle();
  CHECK(handle != -1);

#if defined(_WIN32)
  // The handle IS waitable through WaitForSingleObject -- this is exactly what
  // src/network/io_backend_wsa_poll.cpp does for the no-fd path.
  event.Notify();
  CHECK(::WaitForSingleObject(reinterpret_cast<HANDLE>(handle), 0) ==
        WAIT_OBJECT_0);

  // ... but it is NOT a Winsock socket. WSAPoll must reject it explicitly
  // instead of silently polling a non-socket handle. If someone re-implements
  // WakeEvent on Windows with socketpair, this assertion flips and forces a
  // review of the io_backend_wsa_poll assumption.
  WSAPOLLFD descriptor{};
  descriptor.fd = static_cast<SOCKET>(handle);
  descriptor.events = POLLIN;
  descriptor.revents = 0;
  const int result = ::WSAPoll(&descriptor, 1, 0);
  CHECK(result == SOCKET_ERROR);
  CHECK(::WSAGetLastError() == WSAENOTSOCK);
#else
  // On POSIX the handle IS a pollable fd (io_backend_epoll dependency).
  event.Notify();
  struct pollfd descriptor{static_cast<int>(handle), POLLIN, 0};
  CHECK(::poll(&descriptor, 1, 1000) == 1);
  CHECK((descriptor.revents & POLLIN) != 0);
  event.Drain();
  struct pollfd drained{static_cast<int>(handle), POLLIN, 0};
  CHECK(::poll(&drained, 1, 0) == 0);
#endif
}

// ---------------------------------------------------------------------------
// 2. futex (Windows only; the header defines nothing on POSIX)
// ---------------------------------------------------------------------------

#if defined(_WIN32)

using go2cpp::platform::FutexAvailable;
using go2cpp::platform::FutexWaitOutcome;
using go2cpp::platform::FutexWaitWord;
using go2cpp::platform::FutexWakeAll;
using go2cpp::platform::FutexWakeOne;

void TestFutexAvailability() {
  // Fast path exists on Windows 8+. The Windows 7 fallback loop is covered
  // separately by TestFutexSpinFallback (FutexAvailable()==false cannot be
  // injected: the API table is an inline static with no test hook).
  CHECK(FutexAvailable());
}

void TestFutexFastPath() {
  std::atomic<std::uint32_t> word{5};
  const std::int64_t start = NowNanos();
  const FutexWaitOutcome outcome =
      FutexWaitWord(&word, 0, std::chrono::steady_clock::now() +
                                    std::chrono::seconds(2));
  CHECK(outcome == FutexWaitOutcome::kValueChanged);
  // The user-space compare must avoid the kernel round trip.
  CHECK(ElapsedMs(start) < 10);
}

void TestFutexLostWakeup() {
  // A wake that arrives BEFORE any waiter is not remembered: futex and
  // WaitOnAddress only signal threads already queued on the address. If the
  // implementation ever starts remembering wake counts, this returns
  // kValueChanged/kWoken instead of kTimedOut and the test goes red.
  std::atomic<std::uint32_t> word{1};
  FutexWakeOne(&word);
  const std::int64_t start = NowNanos();
  const FutexWaitOutcome outcome =
      FutexWaitWord(&word, 1, std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(50));
  CHECK(outcome == FutexWaitOutcome::kTimedOut);
  const std::int64_t elapsed = ElapsedMs(start);
  CHECK(elapsed >= 45);
  CHECK(elapsed < 1000);
}

void TestFutexWoken() {
  std::atomic<std::uint32_t> word{0};
  std::atomic<int> outcome{99};
  std::thread waiter([&]() {
    const FutexWaitOutcome result =
        FutexWaitWord(&word, 0, std::chrono::steady_clock::now() +
                                      std::chrono::seconds(5));
    outcome.store(static_cast<int>(result));
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  word.store(9);
  FutexWakeOne(&word);
  waiter.join();

  CHECK(outcome.load() == static_cast<int>(FutexWaitOutcome::kWoken));
}

void TestFutexTimeout() {
  std::atomic<std::uint32_t> word{0};
  const std::int64_t start = NowNanos();
  const FutexWaitOutcome outcome =
      FutexWaitWord(&word, 0, std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(50));
  CHECK(outcome == FutexWaitOutcome::kTimedOut);
  const std::int64_t elapsed = ElapsedMs(start);
  // WaitOnAddress timeouts are millisecond-granular with a ~15.6 ms timer
  // tick, and must never fire early.
  CHECK(elapsed >= 45);
  CHECK(elapsed < 1000);
}

void TestFutexExpiredDeadline() {
  std::atomic<std::uint32_t> word{0};
  const std::int64_t start = NowNanos();
  const FutexWaitOutcome outcome =
      FutexWaitWord(&word, 0, std::chrono::steady_clock::now() -
                                    std::chrono::milliseconds(1));
  CHECK(outcome == FutexWaitOutcome::kTimedOut);
  CHECK(ElapsedMs(start) < 20);
}

void TestFutexGenerationWrap() {
  // The generation word is a uint32 counter that wraps. Treating the compare
  // as an ordered comparison (or as a signed value) would miss the wrap.
  std::atomic<std::uint32_t> word{0xFFFFFFFFu};
  std::atomic<int> outcome{99};
  std::thread waiter([&]() {
    const FutexWaitOutcome result =
        FutexWaitWord(&word, 0xFFFFFFFFu, std::chrono::steady_clock::now() +
                                              std::chrono::seconds(2));
    outcome.store(static_cast<int>(result));
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  word.store(0);
  FutexWakeAll(&word);
  waiter.join();

  // Either kWoken or kValueChanged is acceptable -- both prove the observer
  // saw the wrap. kTimedOut proves it did not.
  CHECK(outcome.load() != static_cast<int>(FutexWaitOutcome::kTimedOut));
}

void TestFutexSpinFallback() {
  // Windows 7 / old SDK fallback: bounded back-off polling with no kernel wait
  // queue. It must converge on the deadline and observe value changes.
  std::atomic<std::uint32_t> word{7};
  std::int64_t start = NowNanos();
  FutexWaitOutcome outcome = go2cpp::platform::detail::FutexSpinWait(
      &word, 7, std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(30));
  CHECK(outcome == FutexWaitOutcome::kTimedOut);
  CHECK(ElapsedMs(start) >= 25);
  CHECK(ElapsedMs(start) < 2000);

  std::atomic<std::uint32_t> changing{7};
  std::thread changer([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    changing.store(8);
  });
  start = NowNanos();
  outcome = go2cpp::platform::detail::FutexSpinWait(
      &changing, 7, std::chrono::steady_clock::now() + std::chrono::seconds(2));
  changer.join();
  CHECK(outcome == FutexWaitOutcome::kValueChanged);
  CHECK(ElapsedMs(start) < 1500);

  std::atomic<std::uint32_t> expired{0};
  start = NowNanos();
  outcome = go2cpp::platform::detail::FutexSpinWait(
      &expired, 0, std::chrono::steady_clock::now() -
                       std::chrono::milliseconds(1));
  CHECK(outcome == FutexWaitOutcome::kTimedOut);
  CHECK(ElapsedMs(start) < 20);
}

void TestFutexApiShape() {
  // WakeByAddress* is VOID. Fabricating a "wake count" would let callers
  // believe they can tell whether anyone was waiting -- they cannot.
  static_assert(
      std::is_void_v<decltype(FutexWakeOne(
          std::declval<std::atomic<std::uint32_t>*>()))>,
      "FutexWakeOne must not fabricate a wake count");
  static_assert(
      std::is_void_v<decltype(FutexWakeAll(
          std::declval<std::atomic<std::uint32_t>*>()))>,
      "FutexWakeAll must not fabricate a wake count");
  // Outcome values mirror the Linux futex return codes (0/-1-EAGAIN/ETIMEDOUT).
  CHECK(static_cast<int>(FutexWaitOutcome::kWoken) == 0);
  CHECK(static_cast<int>(FutexWaitOutcome::kValueChanged) == 1);
  CHECK(static_cast<int>(FutexWaitOutcome::kTimedOut) == 2);
}

#endif  // _WIN32

// ---------------------------------------------------------------------------
// 3. atomic_file
// ---------------------------------------------------------------------------

void TestAtomicRenameReadOnlyTarget() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string source = dir.File("source.txt");
  const std::string target = dir.File("target.txt");
  CHECK(WriteAll(source, "payload"));
  CHECK(WriteAll(target, "old"));

  go2cpp::error::ErrorPtr error;
#if defined(_WIN32)
  // MoveFileExW refuses to replace a read-only destination with
  // ERROR_ACCESS_DENIED; the implementation retries 10 x 100 ms before giving
  // up. Deleting the retry loop makes this return in <100 ms and fails the
  // elapsed-time assertion below.
  ::SetFileAttributesW(std::filesystem::path(target).c_str(),
                       FILE_ATTRIBUTE_READONLY);
  const std::int64_t start = NowNanos();
  const bool renamed = go2cpp::platform::AtomicRename(source, target, &error);
  const std::int64_t elapsed = ElapsedMs(start);
  CHECK(!renamed);
  CHECK(error != nullptr);
  if (error != nullptr) {
    CHECK(error->Code() == go2cpp::error::ErrorCode::kPermissionDenied);
    CHECK(error->Message().find("AtomicRename") != std::string::npos);
  }
  // 只读目标是**永久**错误：MoveFileExW 报 ERROR_ACCESS_DENIED，但目标属性
  // 不会因为等待而改变。实现在探测到 FILE_ATTRIBUTE_READONLY 后立即失败，
  // 不再重试 10 x 100 ms —— 所以这里断言「快速失败」，而不是「耗时 >= 900ms」。
  CHECK(elapsed < 500);
  CHECK(std::filesystem::exists(source));
  CHECK(std::filesystem::exists(target));

  // Recovery after the retry window: clear the attribute and rename again.
  ::SetFileAttributesW(std::filesystem::path(target).c_str(),
                       FILE_ATTRIBUTE_NORMAL);
  error.reset();
  CHECK(go2cpp::platform::AtomicRename(source, target, &error));
  CHECK(error == nullptr);
  CHECK(ReadAll(target) == "payload");
  CHECK(!std::filesystem::exists(source));
#else
  // POSIX rename needs write permission on the *directory*, not on the file,
  // so a read-only target is replaced atomically and immediately.
  const std::int64_t start = NowNanos();
  const bool renamed = go2cpp::platform::AtomicRename(source, target, &error);
  CHECK(renamed);
  CHECK(error == nullptr);
  CHECK(ElapsedMs(start) < 500);
  CHECK(ReadAll(target) == "payload");
  CHECK(!std::filesystem::exists(source));
#endif
}

void TestDeleteFileParentIsFile() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string blocker = dir.File("blocker");
  CHECK(WriteAll(blocker, "not a directory"));
  const std::string child = blocker + "/child";

  go2cpp::error::ErrorPtr error;
  CHECK(!go2cpp::platform::DeleteFileIfExists(child, &error));
  CHECK(error != nullptr);
  if (error != nullptr) {
    CHECK(error->Message().find("DeleteFileIfExists") != std::string::npos);
    // POSIX ENOTDIR / Windows ERROR_DIRECTORY both mean "a path component is
    // not a directory" and must map to kInvalidArgument on both platforms.
    // Without this mapping Windows used to return kIOError, silently
    // re-introducing the platform divergence the parent-path check removed.
    CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
#if defined(_WIN32)
    CHECK(error->Message().find("code=267") != std::string::npos);
#else
    CHECK(error->Message().find("code=" + std::to_string(ENOTDIR)) !=
          std::string::npos);
#endif
  }

  // Idempotent success for a plain missing file under an existing directory.
  error.reset();
  CHECK(go2cpp::platform::DeleteFileIfExists(dir.File("missing"), &error));
  CHECK(error == nullptr);
}

void TestAtomicRenameCrossVolume() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string source = dir.File("cross_source.txt");
  CHECK(WriteAll(source, "cross"));

  go2cpp::error::ErrorPtr error;
#if defined(_WIN32)
  // This project deliberately does NOT set MOVEFILE_COPY_ALLOWED: a
  // cross-volume rename is refused with ERROR_NOT_SAME_DEVICE instead of
  // silently degrading into a non-atomic copy+delete. That is different from
  // the common MoveFileEx usage and is the intended contract.
  const std::string other = FindWritableOtherVolume(dir.path().string());
  if (!other.empty()) {
    const std::string target = other + "g2c_cross_target.txt";
    CHECK(!go2cpp::platform::AtomicRename(source, target, &error));
    CHECK(error != nullptr);
    if (error != nullptr) {
      CHECK(error->Code() == go2cpp::error::ErrorCode::kFailedPrecondition);
    }
    CHECK(std::filesystem::exists(source));
  } else {
    // The DSH sandbox only allows writes under TMP, so a second writable
    // volume cannot be constructed here. The explicit-error contract is still
    // exercised through an unreachable volume: the rename must fail loudly and
    // must not drop the source file.
    CHECK(!go2cpp::platform::AtomicRename(source, "Q:\\g2c_cross_target.txt",
                                          &error));
    CHECK(error != nullptr);
    if (error != nullptr) {
      CHECK(error->Code() == go2cpp::error::ErrorCode::kNotFound);
    }
    CHECK(std::filesystem::exists(source));
  }
#else
  // /dev/shm is a tmpfs mount, /tmp lives on the root filesystem: different
  // st_dev values, so rename(2) must fail with EXDEV.
  struct stat shm_stat {};
  CHECK(::stat("/dev/shm", &shm_stat) == 0);
  CHECK((shm_stat.st_mode & S_IFMT) == S_IFDIR);
  CHECK(::access("/dev/shm", W_OK) == 0);
  struct stat temp_stat {};
  CHECK(::stat(dir.path().c_str(), &temp_stat) == 0);
  CHECK(temp_stat.st_dev != shm_stat.st_dev);

  const std::string target =
      "/dev/shm/g2c_cross_target_" +
      std::to_string(static_cast<long long>(::getpid())) + ".txt";
  CHECK(!go2cpp::platform::AtomicRename(source, target, &error));
  CHECK(error != nullptr);
  if (error != nullptr) {
    CHECK(error->Code() == go2cpp::error::ErrorCode::kFailedPrecondition);
  }
  CHECK(std::filesystem::exists(source));
  CHECK(!std::filesystem::exists(target));
#endif
}

// ---------------------------------------------------------------------------
// 4. steady_clock
// ---------------------------------------------------------------------------

void TestSteadyClockMonotonic() {
  // 100k samples must never go backwards. Accumulate violations instead of
  // calling CHECK in the loop (which would print 100k lines on failure).
  std::int64_t previous = go2cpp::platform::SteadyNanos();
  CHECK(previous > 0);
  int violations = 0;
  for (int index = 0; index < 100000; ++index) {
    const std::int64_t current = go2cpp::platform::SteadyNanos();
    if (current < previous) {
      ++violations;
    }
    previous = current;
  }
  CHECK(violations == 0);
}

void TestSleepNanosContract() {
  using go2cpp::platform::SleepNanos;

  for (int attempt = 0; attempt < 10; ++attempt) {
    const std::int64_t start = NowNanos();
    SleepNanos(5 * 1000 * 1000);
    const std::int64_t slept = NowNanos() - start;
    CHECK(slept >= 5 * 1000 * 1000);
    CHECK(slept < 200 * 1000 * 1000);
  }

  // Non-positive requests return immediately.
  std::int64_t start = NowNanos();
  SleepNanos(0);
  CHECK(NowNanos() - start < 2 * 1000 * 1000);
  start = NowNanos();
  SleepNanos(-1000);
  CHECK(NowNanos() - start < 2 * 1000 * 1000);
}

// ---------------------------------------------------------------------------
// 5. socket_option
// ---------------------------------------------------------------------------

void TestSocketOptionReuse() {
  go2cpp::error::ErrorPtr error;
#if defined(_WIN32)
  const SOCKET first = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  CHECK(first != INVALID_SOCKET);
  // SetReuseAddr takes an int: the SOCKET handle must fit. Windows handles are
  // small in practice; if this ever fails the interface itself needs widening.
  CHECK(static_cast<unsigned long long>(first) <= 0x7FFFFFFFull);

  CHECK(go2cpp::platform::SetReuseAddr(static_cast<int>(first), &error));
  CHECK(error == nullptr);

  // Direct evidence that SO_EXCLUSIVEADDRUSE (not SO_REUSEADDR) was set.
  BOOL exclusive = FALSE;
  int length = static_cast<int>(sizeof(exclusive));
  CHECK(::getsockopt(first, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<char*>(&exclusive), &length) == 0);
  CHECK(exclusive == TRUE);

  // SO_LINGER must NOT be set on the listening socket. Windows inherits
  // socket options into every accepted connection, so LINGER{1,0} here would
  // turn every connection close into an RST (dropping unsent data, peer sees
  // ECONNRESET instead of EOF). This assertion is the regression guard.
  linger linger_value{};
  length = static_cast<int>(sizeof(linger_value));
  CHECK(::getsockopt(first, SOL_SOCKET, SO_LINGER,
                     reinterpret_cast<char*>(&linger_value), &length) == 0);
  CHECK(linger_value.l_onoff == 0);
  CHECK(linger_value.l_linger == 0);

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  CHECK(::bind(first, reinterpret_cast<sockaddr*>(&address),
               static_cast<int>(sizeof(address))) == 0);
  int address_length = static_cast<int>(sizeof(address));
  CHECK(::getsockname(first, reinterpret_cast<sockaddr*>(&address),
                      &address_length) == 0);
  CHECK(::listen(first, 4) == 0);

  // An accepted connection must not inherit a linger either.
  const SOCKET linger_peer = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  CHECK(linger_peer != INVALID_SOCKET);
  CHECK(::connect(linger_peer, reinterpret_cast<sockaddr*>(&address),
                  static_cast<int>(sizeof(address))) == 0);
  const SOCKET linger_accepted = ::accept(first, nullptr, nullptr);
  CHECK(linger_accepted != INVALID_SOCKET);
  if (linger_accepted != INVALID_SOCKET) {
    linger accepted_linger{};
    length = static_cast<int>(sizeof(accepted_linger));
    CHECK(::getsockopt(linger_accepted, SOL_SOCKET, SO_LINGER,
                       reinterpret_cast<char*>(&accepted_linger), &length) == 0);
    CHECK(accepted_linger.l_onoff == 0);
    ::closesocket(linger_accepted);
  }
  ::closesocket(linger_peer);

  const SOCKET second = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  CHECK(second != INVALID_SOCKET);
  CHECK(go2cpp::platform::SetReuseAddr(static_cast<int>(second), &error));
  CHECK(error == nullptr);
  // Port-hijack regression: with SO_EXCLUSIVEADDRUSE a second bind on the same
  // port MUST fail. If the implementation regresses to SO_REUSEADDR, this bind
  // succeeds and the test goes red.
  CHECK(::bind(second, reinterpret_cast<sockaddr*>(&address),
               static_cast<int>(sizeof(address))) == SOCKET_ERROR);
  CHECK(::WSAGetLastError() == WSAEADDRINUSE);

  ::closesocket(second);
  ::closesocket(first);
#else
  const int first = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(first >= 0);
  CHECK(go2cpp::platform::SetReuseAddr(first, &error));
  CHECK(error == nullptr);

  int reuse = 0;
  socklen_t length = static_cast<socklen_t>(sizeof(reuse));
  CHECK(::getsockopt(first, SOL_SOCKET, SO_REUSEADDR, &reuse, &length) == 0);
  CHECK(reuse == 1);

  // POSIX path must NOT set SO_LINGER (that is the Windows-only workaround).
  linger linger_value{};
  length = static_cast<socklen_t>(sizeof(linger_value));
  CHECK(::getsockopt(first, SOL_SOCKET, SO_LINGER, &linger_value, &length) == 0);
  CHECK(linger_value.l_onoff == 0);

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  CHECK(::bind(first, reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) == 0);
  socklen_t address_length = static_cast<socklen_t>(sizeof(address));
  CHECK(::getsockname(first, reinterpret_cast<sockaddr*>(&address),
                      &address_length) == 0);
  CHECK(::listen(first, 4) == 0);

  const int second = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(second >= 0);
  CHECK(go2cpp::platform::SetReuseAddr(second, &error));
  CHECK(error == nullptr);
  // SO_REUSEADDR only reuses TIME_WAIT; it must not allow two listeners on the
  // same address (that would be SO_REUSEPORT).
  CHECK(::bind(second, reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) == -1);
  CHECK(errno == EADDRINUSE);

  ::close(second);
  ::close(first);
#endif
}

void TestSocketOptionInvalidFd() {
  go2cpp::error::ErrorPtr error;

  // Invalid descriptor: Linux EBADF / Windows WSAENOTSOCK (after WSAStartup).
  CHECK(!go2cpp::platform::SetReuseAddr(-1, &error));
  CHECK(error != nullptr);
  if (error != nullptr) {
    CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
    CHECK(error->Message().find("SetReuseAddr") != std::string::npos);
#if defined(_WIN32)
    // SocketHandle is uintptr_t on Windows, so -1 becomes INVALID_SOCKET
    // (18446744073709551615) in the context string. Assert the value that is
    // actually formatted instead of the POSIX "fd=-1" spelling.
    CHECK(error->Message().find("fd=" + std::to_string(
                                           kInvalidSocket)) !=
          std::string::npos);
#else
    CHECK(error->Message().find("fd=-1") != std::string::npos);
#endif
  }

  // A valid descriptor that is not a socket must also map to
  // kInvalidArgument (ENOTSOCK / WSAENOTSOCK), not to the kIOError fallback.
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file_path = dir.File("plain.txt");
  CHECK(WriteAll(file_path, "not a socket"));
#if defined(_WIN32)
  const int file_fd = ::_open(file_path.c_str(), _O_RDONLY | _O_BINARY);
  CHECK(file_fd >= 0);
  if (file_fd >= 0) {
    error.reset();
    CHECK(!go2cpp::platform::SetReuseAddr(file_fd, &error));
    CHECK(error != nullptr);
    if (error != nullptr) {
      CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
    }
    ::_close(file_fd);
  }
#else
  const int file_fd = ::open(file_path.c_str(), O_RDONLY);
  CHECK(file_fd >= 0);
  if (file_fd >= 0) {
    error.reset();
    CHECK(!go2cpp::platform::SetReuseAddr(file_fd, &error));
    CHECK(error != nullptr);
    if (error != nullptr) {
      CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
    }
    ::close(file_fd);
  }
#endif
}


// ---------------------------------------------------------------------------
// 6. DeleteFileIfExists must never delete a directory (P1 regression)
// ---------------------------------------------------------------------------
//
// Before the fix the POSIX branch used remove(3), which turns into rmdir for
// directories: passing an empty directory path silently deleted it and returned
// true, while Windows DeleteFileW failed with ERROR_ACCESS_DENIED. The same
// misuse damaged data on Linux and reported an error on Windows. The contract
// now is "directory = false on both platforms".
void TestDeleteFileRejectsDirectory() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string empty_dir = dir.File("empty_subdir");
  std::error_code ec;
  CHECK(std::filesystem::create_directory(empty_dir, ec) && !ec);

  go2cpp::error::ErrorPtr error;
  CHECK(!go2cpp::platform::DeleteFileIfExists(empty_dir, &error));
  CHECK(error != nullptr);
  if (error != nullptr) {
    // POSIX unlink(2) -> EISDIR; Windows DeleteFileW -> probed ERROR_DIRECTORY.
    // Both map to kInvalidArgument through MapSystemErrorCode().
    CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
    CHECK(error->Message().find("DeleteFileIfExists") != std::string::npos);
  }
  CHECK(std::filesystem::is_directory(empty_dir));
  // The directory must still be writable after the failed delete.
  CHECK(WriteAll(dir.File("empty_subdir/marker"), "alive"));

  // Non-empty directory: still a directory error, not a "file is in use" one.
  error.reset();
  CHECK(!go2cpp::platform::DeleteFileIfExists(empty_dir, &error));
  CHECK(error != nullptr);
  if (error != nullptr) {
    CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
  }
  CHECK(std::filesystem::is_directory(empty_dir));
}

// ---------------------------------------------------------------------------
// 7. AtomicRename must reject a directory target quickly and consistently
// ---------------------------------------------------------------------------
void TestAtomicRenameRejectsDirectoryTarget() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string source = dir.File("src.txt");
  const std::string target_dir = dir.File("target_dir");
  CHECK(WriteAll(source, "payload"));
  std::error_code ec;
  CHECK(std::filesystem::create_directory(target_dir, ec) && !ec);

  go2cpp::error::ErrorPtr error;
  const std::int64_t start = NowNanos();
  CHECK(!go2cpp::platform::AtomicRename(source, target_dir, &error));
  const std::int64_t elapsed = ElapsedMs(start);
  CHECK(error != nullptr);
  if (error != nullptr) {
    // POSIX rename(2) -> EISDIR; Windows MoveFileExW -> probed ERROR_DIRECTORY.
    CHECK(error->Code() == go2cpp::error::ErrorCode::kInvalidArgument);
  }
  // A directory target is permanent: the Windows 10 x 100 ms retry loop must
  // not be entered (without the attribute probe this takes >= 900 ms).
  CHECK(elapsed < 500);
  CHECK(std::filesystem::exists(source));
  CHECK(std::filesystem::is_directory(target_dir));
}

// ---------------------------------------------------------------------------
// 8. dirent_compat::ForEachDirEntry
// ---------------------------------------------------------------------------
void TestForEachDirEntry() {
  SKIP_IF_NO_TEMP_DIR(dir);

  // Empty directory: success with zero callbacks (not an error).
  const std::string empty_dir = dir.File("empty");
  std::error_code ec;
  CHECK(std::filesystem::create_directory(empty_dir, ec) && !ec);
  int empty_count = 0;
  ec = go2cpp::platform::ForEachDirEntry(
      empty_dir, [&](const auto&) { ++empty_count; return true; });
  CHECK(!ec);
  CHECK(empty_count == 0);

  CHECK(WriteAll(dir.File("a.txt"), "a"));
  CHECK(WriteAll(dir.File("b.txt"), "b"));
  CHECK(WriteAll(dir.File("c.txt"), "c"));
  CHECK(std::filesystem::create_directory(dir.File("sub"), ec) && !ec);

  std::vector<std::string> names;
  ec = go2cpp::platform::ForEachDirEntry(
      dir.path().string(), [&](const auto& entry) {
        names.push_back(entry.path().filename().string());
        return true;
      });
  CHECK(!ec);
  CHECK(names.size() == 5);  // empty + a.txt + b.txt + c.txt + sub
  std::sort(names.begin(), names.end());
  CHECK(names.size() == 5 && names[0] == "a.txt" && names[1] == "b.txt" &&
        names[2] == "c.txt" && names[3] == "empty" && names[4] == "sub");
  for (const std::string& name : names) {
    CHECK(name != "." && name != "..");
  }

  // Callback returning false stops the traversal after one entry.
  int visited = 0;
  ec = go2cpp::platform::ForEachDirEntry(
      dir.path().string(), [&](const auto&) {
        ++visited;
        return false;
      });
  CHECK(!ec);
  CHECK(visited == 1);

  // Missing directory: explicit error_code, no exception.
  ec = go2cpp::platform::ForEachDirEntry(
      dir.File("no-such-dir"), [](const auto&) { return true; });
  CHECK(ec == std::errc::no_such_file_or_directory);

  // A regular file is not a directory: some error, but not "no such file".
  ec = go2cpp::platform::ForEachDirEntry(
      dir.File("a.txt"), [](const auto&) { return true; });
  CHECK(ec);
  CHECK(ec != std::errc::no_such_file_or_directory);

  // Callback exceptions must propagate (only traversal errors are converted).
  bool threw = false;
  try {
    (void)go2cpp::platform::ForEachDirEntry(
        dir.path().string(), [](const auto&) -> bool {
          throw std::runtime_error("callback");
        });
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);

  // Bulk: 1000 entries, every one delivered exactly once.
  const std::string bulk = dir.File("bulk");
  CHECK(std::filesystem::create_directory(bulk, ec) && !ec);
  int write_failures = 0;
  for (int index = 0; index < 1000; ++index) {
    if (!WriteAll(bulk + "/f" + std::to_string(index), "x")) {
      ++write_failures;
    }
  }
  CHECK(write_failures == 0);
  int bulk_count = 0;
  ec = go2cpp::platform::ForEachDirEntry(
      bulk, [&](const auto&) {
        ++bulk_count;
        return true;
      });
  CHECK(!ec);
  CHECK(bulk_count == 1000);
}

// ---------------------------------------------------------------------------
// 9. file_io.hpp primitives (pread/pwrite/fsync/truncate/cloexec/nonblock/wait)
// ---------------------------------------------------------------------------
int OpenReadWriteFd(const std::string& path) {
#if defined(_WIN32)
  return ::_open(path.c_str(), _O_RDWR | _O_CREAT | _O_TRUNC | _O_BINARY,
                 0x0100 | 0x0080 /* _S_IREAD | _S_IWRITE */);
#else
  return ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
#endif
}

int OpenReadOnlyFd(const std::string& path) {
#if defined(_WIN32)
  return ::_open(path.c_str(), _O_RDONLY | _O_BINARY);
#else
  return ::open(path.c_str(), O_RDONLY);
#endif
}

void CloseFd(int fd) {
#if defined(_WIN32)
  (void)::_close(fd);
#else
  (void)::close(fd);
#endif
}

std::int64_t CurrentOffset(int fd) {
#if defined(_WIN32)
  return static_cast<std::int64_t>(::_lseeki64(fd, 0, SEEK_CUR));
#else
  return static_cast<std::int64_t>(::lseek(fd, 0, SEEK_CUR));
#endif
}

void TestFileIoPreadPwrite() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file = dir.File("rw.bin");
  const int fd = OpenReadWriteFd(file);
  CHECK(fd >= 0);
  if (fd < 0) return;

  // Positional writes must not move the file position (offset stays 0).
  CHECK(CurrentOffset(fd) == 0);
  CHECK(go2cpp::platform::Pwrite(fd, "abc", 3, 0) == 3);
  CHECK(go2cpp::platform::Pwrite(fd, "XY", 2, 5) == 2);  // creates a hole
  CHECK(CurrentOffset(fd) == 0);

  // Positional reads must not move it either; the hole reads back as zeroes.
  // The file is 7 bytes long ("abc" + 2-byte hole + "XY").
  char buffer[8] = {0};
  CHECK(go2cpp::platform::Pread(fd, buffer, sizeof(buffer), 0) == 7);
  CHECK(std::memcmp(buffer, "abc\0\0XY", 7) == 0);
  CHECK(CurrentOffset(fd) == 0);

  // Reading past EOF returns 0, not an error.
  CHECK(go2cpp::platform::Pread(fd, buffer, 4, 100) == 0);
  // count == 0 is legal with a null buffer. On Windows this used to hit
  // MSVC's _read buffer validation and fail-fast the whole process.
  CHECK(go2cpp::platform::Pread(fd, nullptr, 0, 0) == 0);
  CHECK(go2cpp::platform::Pwrite(fd, nullptr, 0, 0) == 0);
  // Negative offset is rejected by both platforms.
  errno = 0;
  CHECK(go2cpp::platform::Pread(fd, buffer, 1, -1) == -1);
  CHECK(errno != 0);

  CloseFd(fd);
  // Windows platform limit (documented in file_io.hpp): the CRT simulates
  // pread via _lseeki64 -> _get_osfhandle, which invokes the invalid-parameter
  // handler for a closed fd and fail-fasts the process (0xC0000409) instead of
  // returning -1/EBADF. Only POSIX can promise the recoverable error path.
#if !defined(_WIN32)
  errno = 0;
  CHECK(go2cpp::platform::Pread(fd, buffer, 1, 0) == -1);
  CHECK(errno == EBADF);
#endif
}

void TestFileIoFsync() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file = dir.File("sync.bin");
  const int fd = OpenReadWriteFd(file);
  CHECK(fd >= 0);
  if (fd < 0) return;
  CHECK(go2cpp::platform::Pwrite(fd, "data", 4, 0) == 4);
  CHECK(go2cpp::platform::Fsync(fd) == 0);
  CHECK(go2cpp::platform::Fdatasync(fd) == 0);
  CloseFd(fd);
#if !defined(_WIN32)
  // Same Windows CRT limit as Pread: _commit on a closed fd goes through
  // _get_osfhandle and may fail-fast instead of returning -1/EBADF.
  errno = 0;
  CHECK(go2cpp::platform::Fsync(fd) == -1);
  CHECK(errno != 0);
#endif
}

void TestFileIoTruncate() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file = dir.File("trunc.bin");
  CHECK(WriteAll(file, "0123456789"));

  // Shrink and grow (grow fills with zeroes).
  CHECK(go2cpp::platform::Truncate(file.c_str(), 4) == 0);
  CHECK(ReadAll(file) == "0123");
  CHECK(go2cpp::platform::Truncate(file.c_str(), 8) == 0);
  CHECK(ReadAll(file).size() == 8);

  // Invalid arguments: null path / negative size must set EINVAL.
  errno = 0;
  CHECK(go2cpp::platform::Truncate(nullptr, 1) == -1);
  CHECK(errno == EINVAL);
  errno = 0;
  CHECK(go2cpp::platform::Truncate(file.c_str(), -1) == -1);
  CHECK(errno == EINVAL);

  // Force `_chsize_s` itself (not `_open`) to fail: truncate to a size larger
  // than any volume. MSVC reports this through the RETURN VALUE and does not
  // set errno; without the fix the call returns -1 with errno == 0 (the value
  // left over from an unrelated earlier call), breaking the documented
  // "errno is set on failure" contract. POSIX returns EFBIG + errno.
  //
  // 只在 POSIX 上验证：NTFS 的 `_chsize_s` 对 INT64_MAX 会**真正扩展文件**
  // （不返回错误），实测每次运行都在磁盘上留下几十 GB 的 trunc.bin，把
  // E: 盘写满（2026-11-13 定位）。Windows 侧的错误路径需要注入式测试才能
  // 安全覆盖，这里直接跳过并在文档记录，不拿磁盘当代价。
#if !defined(_WIN32)
  errno = 0;
  CHECK(go2cpp::platform::Truncate(file.c_str(), 0x7FFFFFFFFFFFFFFFLL) == -1);
  CHECK(errno != 0);
#endif
}

void TestFileIoCloExecAndNonBlocking() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file = dir.File("flags.bin");
  CHECK(WriteAll(file, "x"));
  const int fd = OpenReadOnlyFd(file);
  CHECK(fd >= 0);
  if (fd < 0) return;

  CHECK(go2cpp::platform::SetCloExec(fd));
  errno = 0;
  CHECK(!go2cpp::platform::SetCloExec(-1));
  CHECK(errno == EBADF);

#if defined(_WIN32)
  // Real capability gap, must not pretend success.
  errno = 0;
  CHECK(!go2cpp::platform::SetNonBlocking(fd));
  CHECK(errno == ENOTSUP);
#else
  CHECK(go2cpp::platform::SetNonBlocking(fd));
  const int flags = ::fcntl(fd, F_GETFL, 0);
  CHECK(flags >= 0);
  CHECK((flags & O_NONBLOCK) != 0);
  CHECK(::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0);
#endif
  CloseFd(fd);
}

void TestFileIoWaitFd() {
  SKIP_IF_NO_TEMP_DIR(dir);
  const std::string file = dir.File("wait.bin");
  CHECK(WriteAll(file, "x"));
  const int fd = OpenReadOnlyFd(file);
  CHECK(fd >= 0);
  if (fd < 0) return;
#if defined(_WIN32)
  // WSAPoll cannot watch a CRT file fd: explicit capability error, never a
  // fake "timeout".
  errno = 0;
  CHECK(go2cpp::platform::WaitFd(fd, POLLIN, 0) == -1);
  CHECK(errno == ENOTSUP);
#else
  CHECK(go2cpp::platform::WaitFd(fd, POLLIN, 0) == 1);
#endif
  CloseFd(fd);
}

// ---------------------------------------------------------------------------
// 10. last_error error domains
// ---------------------------------------------------------------------------
void TestLastErrorDomains() {
#if defined(_WIN32)
  ::SetLastError(42);
  CHECK(go2cpp::platform::LastErrorCode() == 42);
  ::WSASetLastError(WSAEWOULDBLOCK);
  CHECK(go2cpp::platform::LastSocketErrorCode() == WSAEWOULDBLOCK);
  // The whole point of WsaToErrno: the two domains are NOT comparable directly.
  CHECK(go2cpp::platform::WsaToErrno(WSAEWOULDBLOCK) == EAGAIN);
  CHECK(go2cpp::platform::WsaToErrno(WSAEINTR) == EINTR);
  CHECK(go2cpp::platform::WsaToErrno(WSAEINPROGRESS) == EINPROGRESS);
  CHECK(go2cpp::platform::WsaToErrno(WSAESHUTDOWN) == EPIPE);
  CHECK(go2cpp::platform::WsaToErrno(WSAENOTSOCK) == EBADF);
  CHECK(go2cpp::platform::WsaToErrno(0) == 0);
  CHECK(go2cpp::platform::WsaToErrno(99999) == EIO);
  CHECK(go2cpp::platform::IsWouldBlock(WSAEWOULDBLOCK));
  CHECK(!go2cpp::platform::IsWouldBlock(EAGAIN));
  CHECK(go2cpp::platform::IsInterrupted(WSAEINTR));
  CHECK(go2cpp::platform::IsConnReset(WSAECONNRESET));
#else
  errno = 42;
  CHECK(go2cpp::platform::LastErrorCode() == 42);
  CHECK(go2cpp::platform::LastSocketErrorCode() == 42);
  CHECK(go2cpp::platform::WsaToErrno(12345) == 12345);
  CHECK(go2cpp::platform::IsWouldBlock(EAGAIN));
  CHECK(go2cpp::platform::IsWouldBlock(EWOULDBLOCK));
  CHECK(go2cpp::platform::IsInterrupted(EINTR));
#endif
}

// ---------------------------------------------------------------------------
// 11. socket_compat.hpp primitives
// ---------------------------------------------------------------------------
void TestSocketCompatPrimitives() {
  namespace p = go2cpp::platform;
  const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
  CHECK(IsValidSocket(fd));
  if (!IsValidSocket(fd)) return;

  CHECK(p::SetCloExecSocket(fd));
  CHECK(p::SetNonBlockingSocket(fd));
  CHECK(p::SetBlockingSocket(fd));

  CHECK(p::SetSocketOptionInt(fd, IPPROTO_TCP, TCP_NODELAY, 1));
  int value = -1;
  CHECK(p::GetSocketOptionInt(fd, IPPROTO_TCP, TCP_NODELAY, &value));
  CHECK(value != 0);
  // Null output pointer is rejected locally (no kernel call).
  errno = 0;
  CHECK(!p::GetSocketOptionInt(fd, IPPROTO_TCP, TCP_NODELAY, nullptr));
  CHECK(errno == EINVAL);

  CHECK(!p::SetSocketOptionInt(kInvalidSocket, SOL_SOCKET, SO_REUSEADDR, 1));
  // Invalid handle: both platforms must report failure (docs corrected).
  CHECK(!p::SetCloExecSocket(kInvalidSocket));

  p::CloseSocket(fd);
  p::CloseSocket(kInvalidSocket);  // documented idempotent no-op
}

void TestSocketCompatLoopbackTcp() {
  namespace p = go2cpp::platform;
  const SocketHandle listener = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
  CHECK(IsValidSocket(listener));
  if (!IsValidSocket(listener)) return;
  CHECK(p::SetSocketOptionInt(listener, SOL_SOCKET, SO_REUSEADDR, 1));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  CHECK(::bind(ToNative(listener), reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) == 0);
  socklen_t address_length = static_cast<socklen_t>(sizeof(address));
  CHECK(::getsockname(ToNative(listener), reinterpret_cast<sockaddr*>(&address),
                      &address_length) == 0);
  CHECK(::listen(ToNative(listener), 4) == 0);

  const SocketHandle client = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
  CHECK(IsValidSocket(client));
  if (!IsValidSocket(client)) {
    p::CloseSocket(listener);
    return;
  }
  CHECK(::connect(ToNative(client), reinterpret_cast<sockaddr*>(&address),
                  static_cast<socklen_t>(sizeof(address))) == 0);

  sockaddr_in peer{};
  socklen_t peer_length = static_cast<socklen_t>(sizeof(peer));
  const SocketHandle accepted =
      p::Accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_length);
  CHECK(IsValidSocket(accepted));
  if (IsValidSocket(accepted)) {
    const char payload[] = "ping";
    CHECK(p::Send(client, payload, 4, 0) == 4);
    char buffer[8] = {0};
    CHECK(p::Recv(accepted, buffer, sizeof(buffer), 0) == 4);
    CHECK(std::memcmp(buffer, payload, 4) == 0);
    CHECK(p::ShutdownSocket(accepted, SHUT_WR));
    p::CloseSocket(accepted);
  }
  p::CloseSocket(client);
  p::CloseSocket(listener);
}

void TestSocketCompatPollAndLimits() {
  namespace p = go2cpp::platform;
  const SocketHandle receiver = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  const SocketHandle sender = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  CHECK(IsValidSocket(receiver));
  CHECK(IsValidSocket(sender));
  if (!IsValidSocket(receiver) || !IsValidSocket(sender)) {
    p::CloseSocket(receiver);
    p::CloseSocket(sender);
    return;
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  CHECK(::bind(ToNative(receiver), reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) == 0);
  socklen_t address_length = static_cast<socklen_t>(sizeof(address));
  CHECK(::getsockname(ToNative(receiver), reinterpret_cast<sockaddr*>(&address),
                      &address_length) == 0);

  // No datagram yet: zero timeout reports 0 and leaves revents clear.
  short revents = -1;
  CHECK(PollSocketOnce(receiver, POLLIN, 0, &revents) == 0);
  CHECK(revents == 0);
  CHECK(p::WaitSocket(receiver, POLLIN, 0) == 0);

  CHECK(p::SendTo(sender, "x", 1, 0, reinterpret_cast<sockaddr*>(&address),
                  static_cast<socklen_t>(sizeof(address))) == 1);
  CHECK(PollSocketOnce(receiver, POLLIN, 1000, &revents) == 1);
  CHECK((revents & POLLIN) != 0);

  // Raw zero-timeout probe (Linux uses a bare syscall to bypass the poll hook).
  pollfd entry{};
  entry.fd = ToNative(receiver);
  entry.events = POLLIN;
  entry.revents = 0;
  CHECK(PollSocketsOnce(&entry, 1) == 1);
  CHECK((entry.revents & POLLIN) != 0);
  CHECK(PollSocketsOnce(nullptr, 0) == 0);

#if defined(_WIN32)
  // Windows caps a single send/recv at INT_MAX; the check must happen before
  // the kernel call and report EINVAL.
  errno = 0;
  CHECK(p::Send(sender, "x", static_cast<std::size_t>(INT_MAX) + 1, 0) == -1);
  CHECK(errno == EINVAL);
  errno = 0;
  CHECK(p::Recv(receiver, nullptr, static_cast<std::size_t>(INT_MAX) + 1, 0) ==
        -1);
  CHECK(errno == EINVAL);
#endif
  p::CloseSocket(sender);
  p::CloseSocket(receiver);
}


// ---------------------------------------------------------------------------
// 12b. poll() with more than FD_SETSIZE descriptors (difference record #15).
//
// The removed MinGW select() fallback put every fd into fd_set; Windows
// FD_SET() silently drops entries from index FD_SETSIZE (64) onward, so a
// poll over 80 sockets returned 0 even when the last socket was readable.
// WSAPoll() has no such limit. This test arms the *last* of 80 loopback UDP
// sockets and requires poll() to return exactly that one.
// ---------------------------------------------------------------------------
void TestPollBeyondFdSetSize() {
  namespace p = go2cpp::platform;
  constexpr int kSocketCount = 80;  // > FD_SETSIZE (64)
  std::vector<SocketHandle> sockets;
  sockets.reserve(static_cast<std::size_t>(kSocketCount));
  for (int index = 0; index < kSocketCount; ++index) {
    const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
    if (!IsValidSocket(fd)) {
      CHECK(false && "CreateSocket failed in TestPollBeyondFdSetSize");
      break;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(ToNative(fd), reinterpret_cast<sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) != 0) {
      CHECK(false && "bind failed in TestPollBeyondFdSetSize");
      p::CloseSocket(fd);
      break;
    }
    sockets.push_back(fd);
  }
  CHECK(sockets.size() == static_cast<std::size_t>(kSocketCount));
  if (sockets.size() != static_cast<std::size_t>(kSocketCount)) {
    for (SocketHandle fd : sockets) {
      p::CloseSocket(fd);
    }
    return;
  }

  // Arm the last socket with one datagram; all earlier sockets stay idle.
  sockaddr_in target{};
  target.sin_family = AF_INET;
  target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  target.sin_port = 0;
  socklen_t target_length = static_cast<socklen_t>(sizeof(target));
  CHECK(::getsockname(ToNative(sockets.back()),
                      reinterpret_cast<sockaddr*>(&target),
                      &target_length) == 0);
  CHECK(p::SendTo(sockets.front(), "z", 1, 0,
                  reinterpret_cast<sockaddr*>(&target), target_length) == 1);

  std::vector<pollfd> descriptors(sockets.size());
  for (std::size_t index = 0; index < sockets.size(); ++index) {
    descriptors[index].fd = ToNative(sockets[index]);
    descriptors[index].events = POLLIN;
    descriptors[index].revents = 0;
  }
  int ready = 0;
  do {
    // ::poll resolves to the go2cpp platform wrapper on Windows (net_types.hpp
    // defines it in the global namespace) and to libc poll() on POSIX.
    ready = ::poll(descriptors.data(),
                   static_cast<nfds_t>(descriptors.size()), 2000);
  } while (ready < 0 && errno == EINTR);
  CHECK(ready == 1);
  if (ready == 1) {
    CHECK((descriptors.back().revents & POLLIN) != 0);
    for (std::size_t index = 0; index + 1 < descriptors.size(); ++index) {
      CHECK(descriptors[index].revents == 0);
    }
  }
  for (SocketHandle fd : sockets) {
    p::CloseSocket(fd);
  }
}
// ---------------------------------------------------------------------------
// 12. WakeEvent: Close() racing Notify()/Drain() (handle lifetime state machine)
// ---------------------------------------------------------------------------
void TestWakeEventCloseConcurrent() {
  go2cpp::platform::WakeEvent event;
  std::string error;
  CHECK(event.Open(&error));

  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  for (int index = 0; index < 4; ++index) {
    threads.emplace_back([&] {
      while (!stop.load(std::memory_order_relaxed)) {
        event.Notify();
        event.Drain();
      }
    });
  }
  for (int index = 0; index < 100; ++index) {
    event.Notify();
    event.Drain();
  }
  // Close while users are in flight: the handle must be detached first, the
  // in-flight count drained, and only then the OS handle released.
  event.Close();
  CHECK(!event.valid());
  CHECK(event.NativeHandle() == -1);
  stop.store(true);
  for (std::thread& thread : threads) {
    thread.join();
  }
  // After Close the object is still alive: Notify/Drain are safe no-ops.
  event.Notify();
  event.Drain();
  CHECK(event.NativeHandle() == -1);
  CHECK(!event.valid());

  // Close is idempotent and a later Open is supported again.
  event.Close();
  CHECK(event.Open(&error));
  CHECK(event.valid());
  event.Close();
}

}  // namespace

int main() {
  // Unbuffered stdout so a crash still shows how far the suite got.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(_WIN32)
  // Without WSAStartup, setsockopt returns WSAENOTINITIALISED (10093) and every
  // socket error-code assertion below would measure the wrong thing.
  WSADATA wsa_data{};
  const int startup = ::WSAStartup(MAKEWORD(2, 2), &wsa_data);
  if (startup != 0) {
    std::printf("FAIL: WSAStartup=%d\n", startup);
    return 1;
  }
#endif

  TestWakeEventLifecycle();
  TestWakeEventCoalescing();
  TestWakeEventTimeout();
  TestWakeEventCrossThread();
  TestWakeEventNativeHandleAbility();
#if defined(_WIN32)
  TestFutexAvailability();
  TestFutexFastPath();
  TestFutexLostWakeup();
  TestFutexWoken();
  TestFutexTimeout();
  TestFutexExpiredDeadline();
  TestFutexGenerationWrap();
  TestFutexSpinFallback();
  TestFutexApiShape();
#endif
  TestAtomicRenameReadOnlyTarget();
  TestDeleteFileParentIsFile();
  TestAtomicRenameCrossVolume();
  TestSteadyClockMonotonic();
  TestSleepNanosContract();
  TestSocketOptionReuse();
  TestSocketOptionInvalidFd();
  std::printf("[stage] TestDeleteFileRejectsDirectory\n");
  std::fflush(stdout);
  TestDeleteFileRejectsDirectory();
  std::printf("[stage] TestAtomicRenameRejectsDirectoryTarget\n");
  std::fflush(stdout);
  TestAtomicRenameRejectsDirectoryTarget();
  std::printf("[stage] TestForEachDirEntry\n");
  std::fflush(stdout);
  TestForEachDirEntry();
  std::printf("[stage] TestFileIoPreadPwrite\n");
  std::fflush(stdout);
  TestFileIoPreadPwrite();
  std::printf("[stage] TestFileIoFsync\n");
  std::fflush(stdout);
  TestFileIoFsync();
  std::printf("[stage] TestFileIoTruncate\n");
  std::fflush(stdout);
  TestFileIoTruncate();
  std::printf("[stage] TestFileIoCloExecAndNonBlocking\n");
  std::fflush(stdout);
  TestFileIoCloExecAndNonBlocking();
  std::printf("[stage] TestFileIoWaitFd\n");
  std::fflush(stdout);
  TestFileIoWaitFd();
  std::printf("[stage] TestLastErrorDomains\n");
  std::fflush(stdout);
  TestLastErrorDomains();
  std::printf("[stage] TestSocketCompatPrimitives\n");
  std::fflush(stdout);
  TestSocketCompatPrimitives();
  std::printf("[stage] TestSocketCompatLoopbackTcp\n");
  std::fflush(stdout);
  TestSocketCompatLoopbackTcp();
  std::printf("[stage] TestSocketCompatPollAndLimits\n");
  std::fflush(stdout);
  TestSocketCompatPollAndLimits();
  std::printf("[stage] TestPollBeyondFdSetSize\n");
  std::fflush(stdout);
  TestPollBeyondFdSetSize();
  std::printf("[stage] TestWakeEventCloseConcurrent\n");
  std::fflush(stdout);
  TestWakeEventCloseConcurrent();

  std::printf("platform_cross: %d checks, %d failures, %d skips\n", g_checks,
              g_failures, g_skips);

#if defined(_WIN32)
  ::WSACleanup();
#endif
  return g_failures == 0 ? 0 : 1;
}
