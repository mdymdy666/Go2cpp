/**
 * @file atomic_file.cpp
 * @brief `atomic_file.hpp` 的平台实现。
 */
#include "go2cpp/platform/atomic_file.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#endif

namespace go2cpp::platform {

#if defined(_WIN32)
namespace {

/// @brief UTF-8 → UTF-16（Windows API 只用宽字符）。
std::wstring ToWide(const std::string& s) {
  if (s.empty()) return {};
  const int need = ::MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                         static_cast<int>(s.size()), nullptr, 0);
  if (need <= 0) return {};
  std::wstring out(static_cast<std::size_t>(need), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), need);
  return out;
}

}  // namespace
#endif

bool AtomicRename(const std::string& from, const std::string& to, int* error) {
#if defined(_WIN32)
  const std::wstring wfrom = ToWide(from);
  const std::wstring wto = ToWide(to);
  if (wfrom.empty() || wto.empty()) {
    if (error != nullptr) *error = ERROR_INVALID_PARAMETER;
    return false;
  }
  // MOVEFILE_REPLACE_EXISTING：目标存在时覆盖（对应 POSIX rename 语义）
  // MOVEFILE_WRITE_THROUGH：改名返回前把目录项刷到盘上——缩小「改名后崩溃、文件在但名字丢」
  //   的窗口（Windows 无「目录 fsync」，见 important_docs/platform_diff/WindowsCantDo/01-dir-fsync.md）。
  constexpr DWORD kMoveFlags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
  // 目标被别的进程打开时，Windows 会**随机**返回 ERROR_ACCESS_DENIED（不像 POSIX 允许
  // 「打开中改名」）。curl 在 lib/rename.c:41 用 1 s 重试窗口处理同一问题，这里对齐：
  // 最多 10 次 × 100 ms，只对「可重试」的占用类错误重试，其他错误立刻失败（不掩盖真错）。
  constexpr int kMaxAttempts = 10;
  constexpr DWORD kRetryDelayMs = 100;
  DWORD last_error = 0;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    if (::MoveFileExW(wfrom.c_str(), wto.c_str(), kMoveFlags) != 0) {
      return true;
    }
    last_error = ::GetLastError();
    const bool retryable = last_error == ERROR_ACCESS_DENIED ||
                           last_error == ERROR_SHARING_VIOLATION ||
                           last_error == ERROR_LOCK_VIOLATION;
    if (!retryable) {
      break;
    }
    if (attempt + 1 < kMaxAttempts) {
      ::Sleep(kRetryDelayMs);
    }
  }
  if (error != nullptr) *error = static_cast<int>(last_error);
  return false;
#else
  // POSIX rename 在同一挂载点内是原子的；跨挂载点返回 EXDEV（**不跨卷**）——
  // 这与 Windows 的差别已记入 important_docs/platform_diff/13-equivalence-matrix.md。
  if (::rename(from.c_str(), to.c_str()) != 0) {
    if (error != nullptr) *error = errno;
    return false;
  }
  return true;
#endif
}

bool DeleteFileIfExists(const std::string& path, int* error) {
#if defined(_WIN32)
  const std::wstring wpath = ToWide(path);
  if (wpath.empty()) {
    if (error != nullptr) *error = ERROR_INVALID_PARAMETER;
    return false;
  }
  if (::DeleteFileW(wpath.c_str()) == 0) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return true;  // 幂等
    }
    if (error != nullptr) *error = static_cast<int>(err);
    return false;
  }
  return true;
#else
  if (::remove(path.c_str()) != 0) {
    if (errno == ENOENT) {
      return true;  // 幂等
    }
    if (error != nullptr) *error = errno;
    return false;
  }
  return true;
#endif
}

}  // namespace go2cpp::platform
