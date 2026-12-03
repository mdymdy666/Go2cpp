// 并发豁免（C 类，见 docs/reports/concurrency-full-audit-2026-12-03.md §C）：
// 依赖方向豁免：concurrency 反向依赖 platform，改则循环依赖无法编译。
/**
 * @file atomic_file.cpp
 * @brief `atomic_file.hpp` 的平台实现。
 */
#include "go2cpp/platform/atomic_file.hpp"

#include <chrono>
#include <thread>

#include "error_support.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>  // unlink(2)：目录必须失败（remove(3) 会删空目录）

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
    // 只读目标是**永久**错误：MoveFileExW 同样报 ERROR_ACCESS_DENIED，但
    // 目标属性（FILE_ATTRIBUTE_READONLY）不会因为等待而改变。探测一次属性后
    // 立刻失败，避免被当成「占用类错误」重试 10 次 x 100ms（1s 白阻塞）。
    // 真正的占用（ERROR_SHARING_VIOLATION/LOCK_VIOLATION、或无只读属性的
    // ACCESS_DENIED）仍然走重试。
    if (last_error == ERROR_ACCESS_DENIED) {
      const DWORD target_attr = ::GetFileAttributesW(wto.c_str());
      if (target_attr != INVALID_FILE_ATTRIBUTES &&
          (target_attr & FILE_ATTRIBUTE_READONLY) != 0) {
        break;
      }
      // 目标是**目录**同样是永久错误（MoveFileExW 对目录目标一律报
      // ERROR_ACCESS_DENIED，与「目标被占用」共用错误码）。POSIX rename(2)
      // 在这种情况下返回 EISDIR —— 两平台都必须快速失败且错误域归一：否则
      // Windows 会白等 10 x 100ms，且调用方拿到 kPermissionDenied 而 Linux
      // 是 kInvalidArgument。用 ERROR_DIRECTORY 与 POSIX EISDIR 对齐。
      if (target_attr != INVALID_FILE_ATTRIBUTES &&
          (target_attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        last_error = ERROR_DIRECTORY;
        break;
      }
    }
    if (attempt + 1 < kMaxAttempts) {
      // 标准库睡眠：Windows 上等价于 `::Sleep(100)`（同一次毫秒睡眠）。
      std::this_thread::sleep_for(std::chrono::milliseconds(kRetryDelayMs));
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
    if (err == ERROR_FILE_NOT_FOUND) {
      return true;  // 幂等：文件确实不存在
    }
    if (err == ERROR_PATH_NOT_FOUND) {
      // Windows 把 POSIX 的两种不同语义合并成同一个错误码：
      //   POSIX ENOENT  （父目录在、文件不在）→ 幂等成功
      //   POSIX ENOTDIR （父路径是个普通文件）→ **失败**
      // 这里用父路径的文件属性把两者分开，否则 `a/b/child`（a/b 是文件）
      // 会被误判成「不存在→成功」，与 Linux 行为不一致。
      const auto sep = wpath.find_last_of(L"\\/");
      const std::wstring parent =
          sep == std::wstring::npos ? std::wstring() : wpath.substr(0, sep);
      if (!parent.empty()) {
        const DWORD attr = ::GetFileAttributesW(parent.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES &&
            (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
          // 父路径存在但不是目录 → 等价 POSIX ENOTDIR
          if (error != nullptr) *error = ERROR_DIRECTORY;
          return false;
        }
      }
      return true;  // 父目录存在或也不存在 → 等价 POSIX ENOENT，幂等
    }
    if (err == ERROR_ACCESS_DENIED) {
      // DeleteFileW 对**目录**一律返回 ERROR_ACCESS_DENIED（与真正的权限
      // 拒绝共用错误码）。POSIX 侧用 unlink(2)，对目录返回 EISDIR。这里
      // 探测属性后归一成 ERROR_DIRECTORY，两平台都映射 kInvalidArgument，
      // 且明确「本函数不删目录」——不归一的话调用方会看到 Windows
      // kPermissionDenied / Linux kInvalidArgument 的平台差异。
      const DWORD attr = ::GetFileAttributesW(wpath.c_str());
      if (attr != INVALID_FILE_ATTRIBUTES &&
          (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if (error != nullptr) *error = ERROR_DIRECTORY;
        return false;
      }
    }
    if (error != nullptr) *error = static_cast<int>(err);
    return false;
  }
  return true;
#else
  // **必须用 unlink(2)，不能用 remove(3)**：remove(3) 对目录会转成 rmdir，
  // 于是 `DeleteFileIfExists("某个空目录")` 在 Linux 上会静默删掉那个目录并
  // 返回 true；Windows 的 DeleteFileW 对目录却一定失败。同一个误用（把目录
  // 路径传给「删文件」接口）在两平台一个删数据、一个报错——这是最危险的
  // 那类跨平台差异。unlink(2) 对目录返回 EISDIR，两平台统一为「目录 = 失败」。
  if (::unlink(path.c_str()) != 0) {
    if (errno == ENOENT) {
      return true;  // 幂等
    }
    if (error != nullptr) *error = errno;
    return false;
  }
  return true;
#endif
}

// ---------------------------------------------------------------------------
// ErrorPtr 形态（Loose API 示范）：严格/宽松共用上面的 int* 核心
// ---------------------------------------------------------------------------

bool AtomicRename(const std::string& from, const std::string& to,
                  error::ErrorPtr* err) {
  int code = 0;
  // step1: 平台逻辑只有一份：复用旧 int* 形态（Windows 重试 / POSIX rename）。
  if (AtomicRename(from, to, &code)) {
    // step2: 成功时清空出口，释放调用方可能持有的旧错误。
    if (err != nullptr) {
      err->reset();
    }
    return true;
  }
  // step3: 宽松语义：err == nullptr 时**不构造**错误对象（不分配、不格式化
  //        系统文本），只返回 false——这是「传 nullptr 不产生任何诊断」的实现。
  if (err != nullptr) {
    *err = detail::MakeSystemError("AtomicRename", code,
                                   "from=" + from + ", to=" + to);
  }
  return false;
}

bool DeleteFileIfExists(const std::string& path, error::ErrorPtr* err) {
  int code = 0;
  if (DeleteFileIfExists(path, &code)) {
    if (err != nullptr) {
      err->reset();
    }
    return true;
  }
  if (err != nullptr) {
    *err = detail::MakeSystemError("DeleteFileIfExists", code, "path=" + path);
  }
  return false;
}

}  // namespace go2cpp::platform
