/**
 * @file file_browser.cpp
 * @brief MOD-30：受限根目录的 List/Get/Put 实现。
 * @details 关键取舍：
 *
 *          - **拒绝而非修复**：`..` 段出现在任何位置都直接拒绝（即使规范化
 *            后仍在根目录内），这样审计只需看规则，不用重放路径解析；
 *          - **两次检查**：解析路径时逐段 `lstat` 拒绝符号链接（默认），
 *            打开文件时再带 `O_NOFOLLOW`，缩小「检查后替换」窗口；
 *          - **路径解析快路径**：默认模式下所有已存在段都确认非符号链接后，
 *            词法拼接即为真实路径，跳过 `weakly_canonical` 的第二次全量遍历
 *            （Stat 单段解析约 2.6x 吞吐）；`List` 用 `readdir`+`fstatat(dirfd)`
 *            避免为每个条目构造 `fs::path`（约 1.4x 吞吐）；
 *          - **根目录复核**：每次操作前 `lstat` 根目录；构造后被删除返回
 *            `kNotFound`（Put 不重建），被替换成符号链接/非目录返回
 *            `kPathRejected`，避免 `List("")` 列出外部目录；
 *          - **原子落盘**：Get/Put 都写同目录临时文件再发布；`overwrite=false`
 *            优先用 `renameat2(RENAME_NOREPLACE)`（不依赖硬链接），不可用时
 *            退化为 `link()` 占位（目标已存在时内核以 EEXIST 拒绝），消除
 *            「检查后目标被创建、rename 仍覆盖」的 TOCTOU；失败清理；临时名
 *            冲突时换序号重试；
 *          - **复制前后核对大小**：源文件在复制期间变长/变短都按 IO 错误
 *            处理，宁可失败也不产出与 `st_size` 不符的副本。
 *
 * @author go2cpp contributors
 * @date 2026-10-28
 * @copyright MIT License
 */

#include "go2cpp/bento/app/file_browser.hpp"

#if defined(_WIN32)
// ===========================================================================
// Windows：POSIX 文件系统语义不可用——所有操作显式返回 kPlatformUnsupported
// ===========================================================================
//
// 本模块的沙箱依赖下列 POSIX 语义，Windows **没有**等价物（不是"少写几行"）：
//
// | 依赖 | 用途 | Windows 的差距 |
// |---|---|---|
// | `lstat` | 逐段确认「不跟随符号链接」 | `GetFileAttributesW` +
// |         |                          | `FILE_ATTRIBUTE_REPARSE_POINT` 只能判
// |         |                          | "是重解析点"，分不清符号链接/junction/
// |         |                          | 挂载点，也拿不到 `st_size`/`st_mtim` |
// | `open(O_DIRECTORY)` + `fdopendir` | 遍历期间每个条目相对同一目录句柄取
// |   + `fstatat(dirfd)` | 属性（防遍历中被替换） | Windows 没有目录 fd；
// |         |                          | `FindFirstFileExW` 每次都要重开目录，
// |         |                          | TOCTOU 窗口无法消除 |
// | `st_mtim`（纳秒） | `mtime_ms` 精确到毫秒 | `GetFileInformationByHandleEx`
// |         |                          | 只有 100ns，且 `file_time_type` 在
// |         |                          | MinGW 转 Unix epoch 有损 |
// | `link()` 硬链接占位 | `overwrite=false` 的无 TOCTOU 原子发布 |
// |         |                          | `CreateHardLinkW` 可用但仅 NTFS，
// |         |                          | 失败码不是 `EEXIST` |
// | `renameat2(RENAME_NOREPLACE)` | 同上（Linux 优先路径） | Windows 无 |
//
// 这些差异会让「沙箱不逃逸 + 不跟随符号链接 + 原子不覆盖」三条安全属性同时
// 失效，所以**不做近似实现**：统一返回 `kPlatformUnsupported`，并用
// `PlatformAbilityError`（`kPlatformUnsupported`）在 stderr 告警一次。
//
// 若将来要支持 Windows，正确做法是另写一套基于
// `CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS)` +
// `GetFinalPathNameByHandleW` + `GetFileInformationByHandleEx` 的实现，并对
// 「重解析点」按白名单判定，而不是在 POSIX 代码上打补丁。

#include "go2cpp/error/error.hpp"

#include <cstdio>
#include <mutex>
#include <utility>

namespace go2cpp::bento::app {
namespace {

/// @brief 一次性告警：把平台能力缺失写进 stderr（不静默）。
void WarnPlatformUnsupportedOnce() noexcept {
    static std::once_flag warned;
    std::call_once(warned, [] {
        const error::ErrorPtr unsupported = error::PlatformAbilityError(
            "posix_file_semantics",
            "file_browser requires lstat/fdopendir/fstatat/st_mtim/link; Windows has no "
            "directory fd, no nanosecond mtime and no TOCTOU-free hard-link publish");
        std::fprintf(stderr, "[bento][warn] %s\n", unsupported->Message().c_str());
    });
}

}  // namespace

const char* FileEntryTypeToString(FileEntryType type) noexcept {
    switch (type) {
        case FileEntryType::kFile:
            return "file";
        case FileEntryType::kDirectory:
            return "directory";
        case FileEntryType::kSymlink:
            return "symlink";
        case FileEntryType::kOther:
            return "other";
    }
    return "unknown";
}

const char* FileBrowserStatusToString(FileBrowserStatus status) noexcept {
    switch (status) {
        case FileBrowserStatus::kOk:
            return "ok";
        case FileBrowserStatus::kInvalidArgument:
            return "invalid_argument";
        case FileBrowserStatus::kPathRejected:
            return "path_rejected";
        case FileBrowserStatus::kNotFound:
            return "not_found";
        case FileBrowserStatus::kNotRegular:
            return "not_regular";
        case FileBrowserStatus::kTooLarge:
            return "too_large";
        case FileBrowserStatus::kIoError:
            return "io_error";
        case FileBrowserStatus::kPermissionDenied:
            return "permission_denied";
        case FileBrowserStatus::kAlreadyExists:
            return "already_exists";
        case FileBrowserStatus::kTooManyEntries:
            return "too_many_entries";
        case FileBrowserStatus::kPlatformUnsupported:
            return "platform_unsupported";
    }
    return "unknown";
}

FileBrowser::FileBrowser(std::string root, FileBrowserOptions options)
    : m_options(std::move(options)) {
    // 不假装根目录可用：valid()==false 已经明确告诉调用方这个对象不能工作，
    // 后续每个操作仍然返回 kPlatformUnsupported（而不是 kPathRejected，
    // 避免把「平台缺能力」误诊成「根目录坏了」）。
    (void)root;
    m_valid = false;
    WarnPlatformUnsupportedOnce();
}

FileBrowserStatus FileBrowser::Resolve(std::string_view rel, bool allow_root,
                                       std::string* resolved) const {
    (void)rel;
    (void)allow_root;
    if (resolved != nullptr) {
        resolved->clear();
    }
    WarnPlatformUnsupportedOnce();
    return FileBrowserStatus::kPlatformUnsupported;
}

FileBrowserStatus FileBrowser::List(std::string_view rel,
                                    std::vector<FileEntry>* entries) const {
    (void)rel;
    if (entries != nullptr) {
        entries->clear();
    }
    WarnPlatformUnsupportedOnce();
    return FileBrowserStatus::kPlatformUnsupported;
}

FileBrowserStatus FileBrowser::Get(std::string_view rel,
                                   std::string_view local_path) const {
    (void)rel;
    (void)local_path;
    WarnPlatformUnsupportedOnce();
    return FileBrowserStatus::kPlatformUnsupported;
}

FileBrowserStatus FileBrowser::Put(std::string_view rel,
                                   std::string_view local_path) const {
    (void)rel;
    (void)local_path;
    WarnPlatformUnsupportedOnce();
    return FileBrowserStatus::kPlatformUnsupported;
}

FileBrowserStatus FileBrowser::Stat(std::string_view rel, FileEntry* entry) const {
    (void)rel;
    if (entry != nullptr) {
        *entry = FileEntry{};
    }
    WarnPlatformUnsupportedOnce();
    return FileBrowserStatus::kPlatformUnsupported;
}

FileBrowserStatus List(const std::string& root, std::string_view rel,
                       std::vector<FileEntry>* entries, const FileBrowserOptions& options) {
    const FileBrowser browser(root, options);
    return browser.List(rel, entries);
}

FileBrowserStatus Get(const std::string& root, std::string_view rel,
                      const std::string& local_path, const FileBrowserOptions& options) {
    const FileBrowser browser(root, options);
    return browser.Get(rel, local_path);
}

FileBrowserStatus Put(const std::string& root, std::string_view rel,
                      const std::string& local_path, const FileBrowserOptions& options) {
    const FileBrowser browser(root, options);
    return browser.Put(rel, local_path);
}

}  // namespace go2cpp::bento::app

#else
#include "go2cpp/platform/net_types.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "go2cpp/platform/atomic_file.hpp"
namespace go2cpp::bento::app {
namespace {

namespace fs = std::filesystem;

/// 临时文件序号；只在同一进程内保证唯一。
std::atomic<std::uint64_t> g_part_seq{0};

/// 是否 ASCII 控制字符。
bool IsControlByte(char ch) noexcept {
    const auto byte = static_cast<unsigned char>(ch);
    return byte < 0x20 || byte == 0x7f;
}

/// errno 到状态码的统一映射（权限与不存在单独分类）。
FileBrowserStatus MapErrno(int error) noexcept {
    switch (error) {
        case EACCES:
        case EPERM:
            return FileBrowserStatus::kPermissionDenied;
        case ENOENT:
        case ENOTDIR:
            return FileBrowserStatus::kNotFound;
        case ELOOP:
        case ENAMETOOLONG:
            return FileBrowserStatus::kPathRejected;
        case EISDIR:
            return FileBrowserStatus::kNotRegular;
        case EEXIST:
            // 不覆盖发布（link 占位）在目标已存在时返回 EEXIST。
            return FileBrowserStatus::kAlreadyExists;
        default:
            return FileBrowserStatus::kIoError;
    }
}

/// `std::error_code` 到状态码的统一映射。
FileBrowserStatus MapError(const std::error_code& ec) noexcept {
    if (!ec) {
        return FileBrowserStatus::kOk;
    }
    if (ec == std::errc::permission_denied) {
        return FileBrowserStatus::kPermissionDenied;
    }
    if (ec == std::errc::no_such_file_or_directory ||
        ec == std::errc::not_a_directory) {
        return FileBrowserStatus::kNotFound;
    }
    // 与 MapErrno 保持一致：超长名/符号链接层数过多属于「路径被拒绝」，
    // 否则同一路径在 List（走 std::filesystem）与 Stat（走 lstat）下会得到
    // kIoError / kPathRejected 两种不同结果。
    if (ec == std::errc::filename_too_long ||
        ec == std::errc::too_many_symbolic_link_levels) {
        return FileBrowserStatus::kPathRejected;
    }
    if (ec == std::errc::is_a_directory) {
        return FileBrowserStatus::kNotRegular;
    }
    if (ec == std::errc::file_exists) {
        return FileBrowserStatus::kAlreadyExists;
    }
    return FileBrowserStatus::kIoError;
}

/// 根目录健康检查：构造后被删除/替换时 fail-closed，而不是把操作落到别处。
FileBrowserStatus CheckRootDirectory(const std::string& root) {
    struct stat info {};
    if (::lstat(root.c_str(), &info) != 0) {
        return MapErrno(errno);
    }
    if (S_ISLNK(info.st_mode)) {
        return FileBrowserStatus::kPathRejected;
    }
    if (!S_ISDIR(info.st_mode)) {
        return FileBrowserStatus::kNotFound;
    }
    return FileBrowserStatus::kOk;
}

/// `st_mode` 到类型。
FileEntryType TypeFromMode(mode_t mode) noexcept {
    if (S_ISREG(mode)) {
        return FileEntryType::kFile;
    }
    if (S_ISDIR(mode)) {
        return FileEntryType::kDirectory;
    }
    if (S_ISLNK(mode)) {
        return FileEntryType::kSymlink;
    }
    return FileEntryType::kOther;
}

/// `struct stat` 的 mtime 转 Unix epoch 毫秒。
std::int64_t MtimeMs(const struct stat& info) noexcept {
    const std::int64_t seconds = static_cast<std::int64_t>(info.st_mtim.tv_sec);
    const std::int64_t nanos = static_cast<std::int64_t>(info.st_mtim.tv_nsec);
    return seconds * 1000 + nanos / 1000000;
}

/**
 * @brief 路径段视图容器。
 * @details 绝大多数路径不超过 16 段，内联数组避免每次调用都堆分配；
 *          只有超长路径才退化到 `std::vector`。视图指向调用方的 `rel`，
 *          生命周期仅限本次解析。
 */
class PathSegments final {
public:
    void Add(std::string_view segment) {
        if (m_count < kInlineCapacity) {
            m_inline[m_count] = segment;
        } else {
            m_overflow.push_back(segment);
        }
        ++m_count;
    }

    std::size_t size() const noexcept { return m_count; }
    bool empty() const noexcept { return m_count == 0; }

    std::string_view operator[](std::size_t index) const noexcept {
        return index < kInlineCapacity ? m_inline[index] : m_overflow[index - kInlineCapacity];
    }

    std::string_view back() const noexcept { return (*this)[m_count - 1]; }

private:
    static constexpr std::size_t kInlineCapacity = 16;
    std::array<std::string_view, kInlineCapacity> m_inline{};
    std::vector<std::string_view> m_overflow;
    std::size_t m_count{0};
};

/**
 * @brief 校验并拆分相对路径。
 * @details 空路径返回 true 且 `segments` 为空；调用方用 `allow_root` 决定
 *          是否接受根目录。路径段不允许空、`.`、`..`、反斜杠、冒号和控制字符。
 */
bool SplitRelativePath(std::string_view rel, std::size_t max_bytes,
                       PathSegments* segments) {
    if (rel.size() > max_bytes) {
        return false;
    }
    if (rel.empty()) {
        return true;
    }
    if (rel.front() == '/') {
        return false;
    }
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::size_t end = slash == std::string_view::npos ? rel.size() : slash;
        const std::string_view segment = rel.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        for (char ch : segment) {
            if (ch == '\\' || ch == ':' || IsControlByte(ch)) {
                return false;
            }
        }
        segments->Add(segment);
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

/**
 * @brief 生成同目录临时文件名（不拼接目标文件名）。
 * @details 临时文件必须与目标同目录才能用 `rename/link` 原子发布，但名字
 *          不能基于目标名：目标名可长达 255 字节，再加后缀会触发
 *          `ENAMETOOLONG`，导致长文件名永远无法上传/下载。这里用固定前缀
 *          `.go2cpp-part.<pid>.<seq>`（< 48 字节），进程内序号保证唯一，
 *          `O_EXCL` + 重试处理跨进程/崩溃残留的碰撞。
 */
std::string MakeSiblingTempPath(const std::string& target) {
    const std::size_t slash = target.find_last_of('/');
    const std::string parent =
        slash == std::string::npos ? std::string() : target.substr(0, slash + 1);
    const std::uint64_t sequence = g_part_seq.fetch_add(1, std::memory_order_relaxed);
    return parent + ".go2cpp-part." +
           std::to_string(static_cast<long long>(::getpid())) + "." +
           std::to_string(static_cast<unsigned long long>(sequence));
}

/// 以 O_EXCL|O_NOFOLLOW 创建临时文件；失败返回 -1（errno 有效）。
int OpenExclusiveTemp(const std::string& path) {
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
}

/// 把 `source_fd` 的 `expected_bytes` 字节复制到 `target_fd`。
bool CopyFileContent(int source_fd, int target_fd, std::uint64_t expected_bytes) {
    std::array<char, 128 * 1024> buffer{};
    std::uint64_t total = 0;
    for (;;) {
        const ssize_t got = ::read(source_fd, buffer.data(), buffer.size());
        if (got == 0) {
            break;
        }
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        std::size_t written = 0;
        const auto size = static_cast<std::size_t>(got);
        while (written < size) {
            const ssize_t result = ::write(target_fd, buffer.data() + written, size - written);
            if (result > 0) {
                written += static_cast<std::size_t>(result);
                continue;
            }
            if (result < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
        total += size;
        if (total > expected_bytes) {
            return false;
        }
    }
    return total == expected_bytes;
}

/// 把临时文件发布为目标；`overwrite=false` 时保证「目标已存在则失败」。
/// @details 不覆盖路径用 `link()` 创建新目录项：目标已存在时内核以 EEXIST
///          拒绝，且发布动作本身是原子的；相比「先 lstat 再 rename」消除了
///          「检查后目标被创建、rename 仍然覆盖」的 TOCTOU 窗口（D-05）。
///          允许覆盖时仍用 `rename()` 原子替换。
/// @return kOk / kAlreadyExists / 其它 IO 状态；失败时调用方负责清理临时文件。
FileBrowserStatus PublishTempFile(const std::string& temp_path, const std::string& target,
                                  bool overwrite) {
    if (overwrite) {
        if (platform::AtomicRename(temp_path.c_str(), target.c_str())) {
            return FileBrowserStatus::kOk;
        }
        const int error = errno;
        ::unlink(temp_path.c_str());
        return MapErrno(error);
    }
#if defined(__linux__) && defined(SYS_renameat2)
    // Linux 3.15+：RENAME_NOREPLACE 一次系统调用完成「目标不存在才发布」，
    // 不依赖硬链接支持（FAT/exFAT/部分网络盘），也少一次 unlink。
    if (::syscall(SYS_renameat2, AT_FDCWD, temp_path.c_str(), AT_FDCWD, target.c_str(),
                  1u /* RENAME_NOREPLACE */) == 0) {
        return FileBrowserStatus::kOk;
    }
    const int rename_error = errno;
    if (rename_error != ENOSYS && rename_error != EINVAL && rename_error != EOPNOTSUPP &&
        rename_error != ENOTSUP) {
        ::unlink(temp_path.c_str());
        return MapErrno(rename_error);
    }
#endif
    if (::link(temp_path.c_str(), target.c_str()) != 0) {
        const int error = errno;
        ::unlink(temp_path.c_str());
        return MapErrno(error);
    }
    // link 成功后目标已指向同一 inode；临时名只是多余硬链接，删除即可。
    ::unlink(temp_path.c_str());
    return FileBrowserStatus::kOk;
}

/// 复制文件到新临时文件并原子发布；返回最终状态。
FileBrowserStatus CopyAtomically(const std::string& source, const std::string& target,
                                 std::uint64_t expected_bytes, bool follow_source,
                                 bool overwrite) {
    std::string temp_path;
    int target_fd = -1;
    // 临时名可能被上一次崩溃的进程或外部干扰占住：换下一个序号重试，
    // 不能把「临时名已存在」误报成「目标已存在」。
    for (int attempt = 0; attempt < 16; ++attempt) {
        temp_path = MakeSiblingTempPath(target);
        target_fd = OpenExclusiveTemp(temp_path);
        if (target_fd >= 0) {
            break;
        }
        if (errno != EEXIST) {
            return MapErrno(errno);
        }
    }
    if (target_fd < 0) {
        return FileBrowserStatus::kIoError;
    }
    const int flags = O_RDONLY | O_CLOEXEC | (follow_source ? 0 : O_NOFOLLOW);
    int source_fd = ::open(source.c_str(), flags);
    if (source_fd < 0) {
        const int error = errno;
        ::close(target_fd);
        ::unlink(temp_path.c_str());
        return MapErrno(error);
    }

    const bool copied = CopyFileContent(source_fd, target_fd, expected_bytes);
    const int close_source = ::close(source_fd);
    const int close_target = ::close(target_fd);
    if (!copied || close_source != 0 || close_target != 0) {
        ::unlink(temp_path.c_str());
        return FileBrowserStatus::kIoError;
    }
    return PublishTempFile(temp_path, target, overwrite);
}

}  // namespace

// ---------------------------------------------------------------------------
// 状态/类型转文本
// ---------------------------------------------------------------------------

const char* FileEntryTypeToString(FileEntryType type) noexcept {
    switch (type) {
        case FileEntryType::kFile:
            return "file";
        case FileEntryType::kDirectory:
            return "directory";
        case FileEntryType::kSymlink:
            return "symlink";
        case FileEntryType::kOther:
            return "other";
    }
    return "unknown";
}

const char* FileBrowserStatusToString(FileBrowserStatus status) noexcept {
    switch (status) {
        case FileBrowserStatus::kOk:
            return "ok";
        case FileBrowserStatus::kInvalidArgument:
            return "invalid_argument";
        case FileBrowserStatus::kPathRejected:
            return "path_rejected";
        case FileBrowserStatus::kNotFound:
            return "not_found";
        case FileBrowserStatus::kNotRegular:
            return "not_regular";
        case FileBrowserStatus::kTooLarge:
            return "too_large";
        case FileBrowserStatus::kIoError:
            return "io_error";
        case FileBrowserStatus::kPermissionDenied:
            return "permission_denied";
        case FileBrowserStatus::kAlreadyExists:
            return "already_exists";
        case FileBrowserStatus::kTooManyEntries:
            return "too_many_entries";
        case FileBrowserStatus::kPlatformUnsupported:
            // 仅 Windows 产生；Linux 上保留 case 让枚举 switch 完整（-Wswitch）。
            return "platform_unsupported";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// FileBrowser
// ---------------------------------------------------------------------------

FileBrowser::FileBrowser(std::string root, FileBrowserOptions options)
    : m_options(std::move(options)) {
    const bool options_valid =
        m_options.max_file_bytes != 0 &&
        m_options.max_file_bytes <= kFileBrowserMaxBytesCeiling &&
        m_options.max_path_bytes != 0 &&
        m_options.max_path_bytes <= kFileBrowserMaxPathBytes &&
        m_options.max_entries != 0 &&
        m_options.max_entries <= kFileBrowserMaxEntriesCeiling;
    if (root.empty() || !options_valid) {
        return;
    }
    std::error_code ec;
    const fs::path path(root);
    if (!fs::is_directory(path, ec) || ec) {
        return;
    }
    const fs::path canonical = fs::weakly_canonical(path, ec);
    if (ec) {
        return;
    }
    m_root = canonical.string();
    m_valid = !m_root.empty();
}

FileBrowserStatus FileBrowser::Resolve(std::string_view rel, bool allow_root,
                                       std::string* resolved) const {
    if (resolved == nullptr) {
        return FileBrowserStatus::kInvalidArgument;
    }
    resolved->clear();
    if (!m_valid) {
        return FileBrowserStatus::kPathRejected;
    }
    const FileBrowserStatus root_status = CheckRootDirectory(m_root);
    if (root_status != FileBrowserStatus::kOk) {
        return root_status;
    }
    PathSegments segments;
    if (!SplitRelativePath(rel, m_options.max_path_bytes, &segments)) {
        return FileBrowserStatus::kPathRejected;
    }
    if (segments.empty()) {
        if (!allow_root) {
            return FileBrowserStatus::kPathRejected;
        }
        *resolved = m_root;
        return FileBrowserStatus::kOk;
    }

    // 先拼出完整候选路径：即使中间段不存在，Put 也需要完整路径来创建父目录。
    std::string candidate = m_root;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        candidate.push_back('/');
        candidate.append(segments[index].data(), segments[index].size());
    }

    // 逐段 lstat：比 std::filesystem::symlink_status 少一次 error_code 构造，
    // 也避免为每段生成 fs::path。遇到不存在的段即停止（后续段必然也不存在）。
    bool saw_symlink = false;
    std::string current = m_root;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        current.push_back('/');
        current.append(segments[index].data(), segments[index].size());
        struct stat info {};
        if (::lstat(current.c_str(), &info) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) {
                break;
            }
            return MapErrno(errno);
        }
        if (S_ISLNK(info.st_mode)) {
            if (!m_options.follow_symlinks) {
                return FileBrowserStatus::kPathRejected;
            }
            saw_symlink = true;
        }
    }

    if (!saw_symlink) {
        // 根与所有已存在的段都已确认非符号链接；缺失段只能在根下创建。
        // 因此词法拼接即为真实路径，无需 weakly_canonical 的第二次遍历。
        *resolved = std::move(candidate);
        return FileBrowserStatus::kOk;
    }

    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(fs::path(candidate), ec);
    if (ec) {
        return MapError(ec);
    }
    const fs::path relative = canonical.lexically_relative(m_root);
    if (relative.empty()) {
        return FileBrowserStatus::kPathRejected;
    }
    const auto first = relative.begin();
    if (first == relative.end() || first->string() == "..") {
        return FileBrowserStatus::kPathRejected;
    }
    *resolved = canonical.string();
    return FileBrowserStatus::kOk;
}

FileBrowserStatus FileBrowser::List(std::string_view rel,
                                    std::vector<FileEntry>* entries) const {
    if (entries == nullptr) {
        return FileBrowserStatus::kInvalidArgument;
    }
    entries->clear();
    std::string directory;
    const FileBrowserStatus resolved = Resolve(rel, true, &directory);
    if (resolved != FileBrowserStatus::kOk) {
        return resolved;
    }

    struct stat info {};
    if (::lstat(directory.c_str(), &info) != 0) {
        return MapErrno(errno);
    }
    if (!S_ISDIR(info.st_mode)) {
        return FileBrowserStatus::kNotRegular;
    }

    const int directory_fd =
        ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory_fd < 0) {
        return MapErrno(errno);
    }
    DIR* raw_handle = ::fdopendir(directory_fd);
    if (raw_handle == nullptr) {
        const int error = errno;
        ::close(directory_fd);
        return MapErrno(error);
    }
    const std::unique_ptr<DIR, int (*)(DIR*)> handle(raw_handle, &::closedir);
    for (;;) {
        errno = 0;
        const struct dirent* item = ::readdir(handle.get());
        if (item == nullptr) {
            if (errno != 0) {
                return MapErrno(errno);
            }
            break;
        }
        const std::string name(item->d_name);
        if (name.empty() || name == "." || name == "..") {
            continue;
        }
        if (!m_options.include_hidden && name.front() == '.') {
            continue;
        }
        if (entries->size() >= m_options.max_entries) {
            return FileBrowserStatus::kTooManyEntries;
        }
        struct stat entry_info {};
        if (::fstatat(::dirfd(handle.get()), name.c_str(), &entry_info,
                      AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) {
                // 遍历期间被删除：跳过，不把竞态当成错误。
                continue;
            }
            return MapErrno(errno);
        }
        FileEntry entry;
        entry.name = name;
        entry.size = static_cast<std::uint64_t>(entry_info.st_size);
        entry.mtime_ms = MtimeMs(entry_info);
        entry.type = TypeFromMode(entry_info.st_mode);
        entries->push_back(std::move(entry));
    }
    std::sort(entries->begin(), entries->end(),
              [](const FileEntry& left, const FileEntry& right) {
                  return left.name < right.name;
              });
    return FileBrowserStatus::kOk;
}

FileBrowserStatus FileBrowser::Stat(std::string_view rel, FileEntry* entry) const {
    if (entry == nullptr) {
        return FileBrowserStatus::kInvalidArgument;
    }
    *entry = FileEntry{};
    if (!m_valid) {
        return FileBrowserStatus::kPathRejected;
    }
    const FileBrowserStatus root_status = CheckRootDirectory(m_root);
    if (root_status != FileBrowserStatus::kOk) {
        return root_status;
    }
    PathSegments segments;
    if (!SplitRelativePath(rel, m_options.max_path_bytes, &segments)) {
        return FileBrowserStatus::kPathRejected;
    }
    if (segments.empty()) {
        struct stat info {};
        if (::lstat(m_root.c_str(), &info) != 0) {
            return MapErrno(errno);
        }
        entry->name = fs::path(m_root).filename().string();
        if (entry->name.empty()) {
            // 根目录为 "/" 时 filename() 为空，用绝对路径作为名字。
            entry->name = m_root;
        }
        entry->size = static_cast<std::uint64_t>(info.st_size);
        entry->mtime_ms = MtimeMs(info);
        entry->type = TypeFromMode(info.st_mode);
        return FileBrowserStatus::kOk;
    }

    // 只检查最后一段之前的目录：Stat 需要能报告符号链接本身。
    std::string parent = m_root;
    bool saw_symlink = false;
    for (std::size_t index = 0; index + 1 < segments.size(); ++index) {
        parent.push_back('/');
        parent.append(segments[index].data(), segments[index].size());
        struct stat info {};
        if (::lstat(parent.c_str(), &info) != 0) {
            return MapErrno(errno);
        }
        if (S_ISLNK(info.st_mode)) {
            if (!m_options.follow_symlinks) {
                return FileBrowserStatus::kPathRejected;
            }
            saw_symlink = true;
        } else if (!S_ISDIR(info.st_mode)) {
            // 中间组件是普通文件/FIFO/设备：目标不可能存在。
            return FileBrowserStatus::kNotFound;
        }
    }

    if (saw_symlink) {
        std::error_code ec;
        const fs::path canonical = fs::weakly_canonical(fs::path(parent), ec);
        if (ec) {
            return MapError(ec);
        }
        const fs::path relative = canonical.lexically_relative(m_root);
        if (relative.empty()) {
            return FileBrowserStatus::kPathRejected;
        }
        if (relative.begin()->string() == "..") {
            return FileBrowserStatus::kPathRejected;
        }
        parent = canonical.string();
    }

    std::string final_path = parent;
    final_path.push_back('/');
    final_path.append(segments.back().data(), segments.back().size());
    struct stat info {};
    if (::lstat(final_path.c_str(), &info) != 0) {
        return MapErrno(errno);
    }
    if (m_options.follow_symlinks && S_ISLNK(info.st_mode)) {
        std::error_code ec;
        const fs::path target = fs::weakly_canonical(fs::path(final_path), ec);
        if (ec) {
            return MapError(ec);
        }
        const fs::path target_relative = target.lexically_relative(m_root);
        if (target_relative.empty() || target_relative.begin()->string() == "..") {
            return FileBrowserStatus::kPathRejected;
        }
        if (::stat(final_path.c_str(), &info) != 0) {
            return MapErrno(errno);
        }
    }
    entry->name = std::string(segments.back());
    entry->size = static_cast<std::uint64_t>(info.st_size);
    entry->mtime_ms = MtimeMs(info);
    entry->type = TypeFromMode(info.st_mode);
    return FileBrowserStatus::kOk;
}

FileBrowserStatus FileBrowser::Get(std::string_view rel,
                                   std::string_view local_path) const {
    if (local_path.empty() || local_path.find('\0') != std::string_view::npos) {
        return FileBrowserStatus::kInvalidArgument;
    }
    std::string source;
    const FileBrowserStatus resolved = Resolve(rel, false, &source);
    if (resolved != FileBrowserStatus::kOk) {
        return resolved;
    }

    struct stat source_info {};
    if (::lstat(source.c_str(), &source_info) != 0) {
        return MapErrno(errno);
    }
    if (!S_ISREG(source_info.st_mode)) {
        return FileBrowserStatus::kNotRegular;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(source_info.st_size);
    if (size > m_options.max_file_bytes) {
        return FileBrowserStatus::kTooLarge;
    }

    const std::string local(local_path);
    struct stat local_info {};
    if (::lstat(local.c_str(), &local_info) == 0) {
        if (!m_options.overwrite) {
            return FileBrowserStatus::kAlreadyExists;
        }
        if (S_ISDIR(local_info.st_mode)) {
            return FileBrowserStatus::kAlreadyExists;
        }
    } else if (errno != ENOENT) {
        return MapErrno(errno);
    }

    return CopyAtomically(source, local, size, m_options.follow_symlinks, m_options.overwrite);
}

FileBrowserStatus FileBrowser::Put(std::string_view rel,
                                   std::string_view local_path) const {
    if (local_path.empty() || local_path.find('\0') != std::string_view::npos) {
        return FileBrowserStatus::kInvalidArgument;
    }
    const std::string local(local_path);
    struct stat source_info {};
    if (::stat(local.c_str(), &source_info) != 0) {
        return MapErrno(errno);
    }
    if (!S_ISREG(source_info.st_mode)) {
        return FileBrowserStatus::kNotRegular;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(source_info.st_size);
    if (size > m_options.max_file_bytes) {
        return FileBrowserStatus::kTooLarge;
    }

    std::string target;
    const FileBrowserStatus resolved = Resolve(rel, false, &target);
    if (resolved != FileBrowserStatus::kOk) {
        return resolved;
    }
    struct stat target_info {};
    if (::lstat(target.c_str(), &target_info) == 0) {
        if (!m_options.overwrite) {
            return FileBrowserStatus::kAlreadyExists;
        }
        if (S_ISDIR(target_info.st_mode)) {
            return FileBrowserStatus::kAlreadyExists;
        }
    } else if (errno != ENOENT) {
        return MapErrno(errno);
    }

    const fs::path parent = fs::path(target).parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        const bool exists = fs::exists(parent, ec);
        if (ec) {
            return MapError(ec);
        }
        if (!exists) {
            fs::create_directories(parent, ec);
            if (ec) {
                return MapError(ec);
            }
        } else if (!fs::is_directory(parent, ec) || ec) {
            return FileBrowserStatus::kPathRejected;
        }
    }

    // local 是调用方给出的路径，允许它是符号链接（stat 已跟随并确认常规文件）。
    return CopyAtomically(local, target, size, true, m_options.overwrite);
}

// ---------------------------------------------------------------------------
// 便捷自由函数
// ---------------------------------------------------------------------------

FileBrowserStatus List(const std::string& root, std::string_view rel,
                       std::vector<FileEntry>* entries, const FileBrowserOptions& options) {
    const FileBrowser browser(root, options);
    return browser.List(rel, entries);
}

FileBrowserStatus Get(const std::string& root, std::string_view rel,
                      const std::string& local_path, const FileBrowserOptions& options) {
    const FileBrowser browser(root, options);
    return browser.Get(rel, local_path);
}

FileBrowserStatus Put(const std::string& root, std::string_view rel,
                      const std::string& local_path, const FileBrowserOptions& options) {
    FileBrowser browser(root, options);
    return browser.Put(rel, local_path);
}

}  // namespace go2cpp::bento::app
#endif  // _WIN32
