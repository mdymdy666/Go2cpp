/**
 * @file src/config/directory.cpp
 * @brief 目录化配置中心的实现：层级树快照、强原子目录替换、零锁读、目录监听。
 *
 * ## 模块定位
 *
 * `include/go2cpp/config/directory.hpp` 的实现层。上游是 `tests/config/`
 * 与（后续）子线 B 的动态地址配置；下游只使用标准库、`IniFile`
 * （`config/config.cpp`）、`platform::AtomicRename`/`platform::WakeEvent`
 * 与 Linux inotify / Windows `ReadDirectoryChangesW`。
 *
 * ## 本文件定义什么
 *
 * - `DirectoryTree` 的构建与三键查找（`FlatTable` 在头文件里）；
 * - `DirectorySnapshot`（同一快照内一致读的句柄）；
 * - `DirectoryConfig` 的 `Open`/`Get`/`Set`/`Reload`/`Watch` 全流程；
 * - 目录级原子替换（`renameat2(RENAME_EXCHANGE)` → 两阶段 rename 回退）；
 * - 崩溃残留清理（`<root>.new`/`<root>.old`/`*.tmp`）。
 *
 * ## 阅读建议
 *
 * 先读 `DirectoryTree::Build` 的分组逻辑（为什么值只存一份、索引存下标），
 * 再读 `DirectoryConfig::Set` 的五步（写新树 → 重解析校验 → 目录替换 →
 * 快照切换 → 唤醒监听线程），最后看 `WatchLoop` 的防抖与 watch 重建。
 *
 * ## 边界与陷阱
 *
 * - **写路径整树重写**：一次 `Set` 重写全部 section 文件。设计前提是
 *   「写极少」；高频写请用旧单文件模式；
 * - **`RENAME_EXCHANGE` 会换掉 `<root>` 的 inode**：监听线程的 inotify watch
 *   跟着旧 inode 走，因此 `Set` 成功后必须 `m_wake.Notify()` 让监听线程
 *   重建 watch（见 `WatchLoop` 的 `rebuild` 分支）；
 * - **不 fsync**：目录替换是元数据原子，数据落盘交给 OS。断电场景下
 *   `<root>` 可能是完整旧树或完整新树（rename 原子性保证），不会半棵树；
 *   但「已返回成功的 Set」不保证已在物理介质上（需要 fsync 时自行加）；
 * - `ReadTreeOnDisk` 遇到非法 module/section 名（非 `[A-Za-z0-9._-]`）直接
 *   报错而不是跳过：跳过会让下一次 `Set` 静默丢掉用户手写的键。
 */
#include "go2cpp/config/directory.hpp"

#include "go2cpp/config.hpp"
#include "go2cpp/platform/atomic_file.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(__linux__) && !defined(RENAME_EXCHANGE)
/// Linux 2.6.30+ 的 `renameat2` 交换标志；老内核返回 EINVAL → 走两阶段回退。
#define RENAME_EXCHANGE (1 << 1)
#endif

namespace go2cpp::config {

namespace {

namespace fs = std::filesystem;

/// 默认根在项目根下的子目录名（设计约束 4：`config/<module>/<section>.ini`）。
constexpr const char* kConfigDirName = "config";
/// section 文件后缀。
constexpr const char* kIniSuffix = ".ini";
/// 原子更新时「完整新树」的同级目录后缀。
constexpr const char* kNewSuffix = ".new";
/// 两阶段替换时「旧树」的同级目录后缀（也是崩溃残留名）。
constexpr const char* kOldSuffix = ".old";
/// 单文件写入的临时后缀（与 `platform::AtomicRename` 配合）。
constexpr const char* kTmpSuffix = ".tmp";

/**
 * @brief module/section 名是否是安全的**单个路径段**。
 *
 * @details 目录布局把名字直接变成路径段。允许 `[A-Za-z0-9._-]` 既排除路径
 *          穿越（`/`、`\`、`..`），也避开 Windows 非法字符（`<>:"|?*`）与
 *          INI 节头的 `]`。限制为 ASCII 还顺带消除了跨平台窄编码歧义。
 */
bool IsSafeName(std::string_view name) noexcept {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    for (const char character : name) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                            (character >= 'A' && character <= 'Z') ||
                            (character >= '0' && character <= '9') ||
                            character == '_' || character == '-' || character == '.';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

/// 拼接路径（`std::filesystem` 的编码转换会引入平台差异，这里只用字符串）。
std::string JoinPath(const std::string& base, std::string_view name) {
  if (base.empty()) {
    return std::string(name);
  }
  // 用 fs::path 拼接：Windows 下统一为 '\\'，与测试/fstream 的期望一致
  // （手拼 '/' 会得到混合分隔符，导致 Root() 与 fs::path(base)/name 比较失败）。
  return (std::filesystem::path(base) / std::string(name)).string();
}

/// 路径是否存在（不区分文件/目录；错误码吞掉）。
bool PathExists(const std::string& path) {
    std::error_code ignored;
    return fs::exists(path, ignored);
}

/// 递归删除；不存在视为成功。
bool RemoveTree(const std::string& path, std::string* error) {
    std::error_code code;
    fs::remove_all(path, code);
    if (code) {
        if (error != nullptr) {
            *error = "删除 " + path + " 失败: " + code.message();
        }
        return false;
    }
    return true;
}

/**
 * @brief 目录改名（目标必须不存在）。
 * @note 用 `std::filesystem::rename`：POSIX 下是 `rename(2)`，Windows 下
 *       由 MSVC 实现为 `MoveFileExW`（UTF-8 窄路径按 ACP 解释；本模块的路径
 *       段限制为 ASCII，因此没有编码歧义）。
 */
bool RenamePath(const std::string& from, const std::string& to, std::string* error) {
    std::error_code code;
    fs::rename(from, to, code);
    if (code) {
        if (error != nullptr) {
            *error = "重命名 " + from + " -> " + to + " 失败: " + code.message();
        }
        return false;
    }
    return true;
}

/// `renameat2(RENAME_EXCHANGE)` 的三种结果。
enum class ExchangeResult : std::uint8_t {
    kSwapped = 0,      ///< 已原子交换。
    kUnsupported,      ///< 内核/文件系统不支持（ENOSYS/EINVAL/EOPNOTSUPP）。
    kFailed,           ///< 其他错误（权限、跨设备等），调用方不应回退。
};

/**
 * @brief 原子交换两个目录（Linux `renameat2(RENAME_EXCHANGE)`）。
 * @details 交换后 `left` 与 `right` 的目录内容互换，**任何时刻两边都是完整
 *          目录**。这正是「读者永不见半更新」的目录级保证。
 */
ExchangeResult ExchangeDirs(const std::string& left, const std::string& right) noexcept {
#if defined(__linux__) && defined(SYS_renameat2)
    const long result = ::syscall(SYS_renameat2, AT_FDCWD, left.c_str(), AT_FDCWD,
                                  right.c_str(), RENAME_EXCHANGE);
    if (result == 0) {
        return ExchangeResult::kSwapped;
    }
    if (errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP || errno == EXDEV) {
        return ExchangeResult::kUnsupported;
    }
    return ExchangeResult::kFailed;
#else
    (void)left;
    (void)right;
    return ExchangeResult::kUnsupported;
#endif
}

/**
 * @brief 用 `new_root` 目录替换 `root` 目录（强原子）。
 *
 * ## 步骤
 * step1. `root` 不存在（首次写入）→ 直接改名；
 * step2. 尝试 `RENAME_EXCHANGE`：成功则 `new_root` 持有旧树，删掉即可；
 * step3. 不支持交换 → 两阶段 rename（`root`→`root.old`，`new_root`→`root`，
 *        删 `root.old`）；第二步失败时把 `root.old` 改回 `root` 回滚；
 * step4. 清理失败不回滚（正式树已是完整新树，残留由下次 `Open` 清理）。
 */
bool ReplaceDirectory(const std::string& root, const std::string& new_root,
                      std::string* error) {
    const std::string old_root = root + kOldSuffix;
    // step0: 上次崩溃留下的 old 先清掉，否则两阶段 rename 会失败
    if (PathExists(old_root)) {
        std::string ignored;
        RemoveTree(old_root, &ignored);
    }
    if (!PathExists(root)) {
        return RenamePath(new_root, root, error);  // step1
    }
    const ExchangeResult exchanged = ExchangeDirs(new_root, root);
    if (exchanged == ExchangeResult::kSwapped) {  // step2
        std::string cleanup_error;
        RemoveTree(new_root, &cleanup_error);  // 旧树；失败只留残留
        return true;
    }
    if (exchanged == ExchangeResult::kFailed) {
        if (error != nullptr) {
            *error = "renameat2(RENAME_EXCHANGE) 失败（errno=" +
                     std::to_string(errno) + "），未替换目录";
        }
        return false;
    }
    // step3: 两阶段（Windows 与旧内核/不支持交换的文件系统）
    if (!RenamePath(root, old_root, error)) {
        return false;
    }
    if (!RenamePath(new_root, root, error)) {
        std::string ignored;
        RenamePath(old_root, root, &ignored);  // 回滚：旧树仍是正式树
        return false;
    }
    // step4: 清理旧树；失败不回滚
    std::string cleanup_error;
    RemoveTree(old_root, &cleanup_error);
    return true;
}

/**
 * @brief 清理崩溃残留：`<root>.new`、`<root>.old`、各 module 目录下的 `*.tmp`。
 * @details 进程在「写新树」与「目录替换」之间崩溃会留下这三种残骸。不清理
 *          的话，下次 `Set` 的 `renameat2` 可能换进半个旧树。
 */
bool CleanupStale(const std::string& root, std::string* error) {
    std::string ignored;
    RemoveTree(root + kNewSuffix, &ignored);
    RemoveTree(root + kOldSuffix, &ignored);
    std::error_code code;
    if (!fs::is_directory(root, code)) {
        return true;
    }
    for (const auto& module_entry : fs::directory_iterator(root, code)) {
        if (code) {
            break;
        }
        if (!module_entry.is_directory()) {
            continue;
        }
        std::error_code file_code;
        for (const auto& file_entry : fs::directory_iterator(module_entry.path(), file_code)) {
            if (file_code) {
                break;
            }
            if (!file_entry.is_regular_file()) {
                continue;
            }
            const std::string name = file_entry.path().filename().string();
            if (name.size() > 4 && name.compare(name.size() - 4, 4, kTmpSuffix) == 0) {
                std::error_code remove_code;
                fs::remove(file_entry.path(), remove_code);
            }
        }
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

/// 渲染一个 section 文件：注释头 + `[section]` + `key = escaped-value`。
std::string RenderSectionFile(const std::string& module, const std::string& section,
                              const std::vector<std::string>& lines) {
    std::string text;
    text.reserve(lines.size() * 40 + 128);
    text += "# 由 go2cpp config 目录模式自动生成：";
    text += module;
    text += '/';
    text += section;
    text += kIniSuffix;
    text += '\n';
    text += "# 下一次 Set/Reload 会整树重写本文件；请通过 API 修改。\n[";
    text += section;
    text += "]\n";
    for (const std::string& line : lines) {
        text += line;
        text += '\n';
    }
    return text;
}

/// 原子地写一个文件：先写 `.tmp`，再 `platform::AtomicRename` 覆盖。
bool WriteFileAtomically(const std::string& path, const std::string& content,
                         std::string* error) {
    const std::string temporary = path + kTmpSuffix;
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            if (error != nullptr) {
                *error = "无法写入 " + temporary;
            }
            return false;
        }
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        stream.flush();
        if (!stream) {
            if (error != nullptr) {
                *error = "写入 " + temporary + " 失败";
            }
            std::error_code ignored;
            fs::remove(temporary, ignored);
            return false;
        }
    }
    if (!platform::AtomicRename(temporary, path)) {
        if (error != nullptr) {
            *error = "原子改名 " + temporary + " -> " + path + " 失败";
        }
        std::error_code ignored;
        fs::remove(temporary, ignored);
        return false;
    }
    return true;
}

/**
 * @brief 从目录读整棵树：`<root>/<module>/<section>.ini`。
 *
 * ## 步骤
 * step1. 根不存在 → 空树（目录模式允许空配置）；
 * step2. 逐个子目录当 module；名字不合法直接报错（不静默跳过，否则下一次
 *        `Set` 会丢掉这些键）；
 * step3. 每个 `*.ini` 当 section；用 `IniFile::Load`（稳定快照 + `\xHH` 解码）；
 * step4. 文件内所有键都归文件名对应的 section（节名与文件名不一致时以文件名
 *        为准），保证「读 → 写」round-trip 稳定。
 */
bool ReadTreeOnDisk(const std::string& root, std::vector<detail::TreeEntry>* entries,
                    std::string* error) {
    std::error_code code;
    if (!fs::exists(root, code)) {
        return true;  // step1
    }
    if (!fs::is_directory(root, code)) {
        if (error != nullptr) {
            *error = root + " 不是目录";
        }
        return false;
    }
    for (const auto& module_entry : fs::directory_iterator(root, code)) {
        if (code) {
            if (error != nullptr) {
                *error = "遍历 " + root + " 失败: " + code.message();
            }
            return false;
        }
        if (!module_entry.is_directory()) {
            continue;
        }
        const std::string module = module_entry.path().filename().string();
        if (!IsSafeName(module)) {
            if (error != nullptr) {  // step2
                *error = "module 目录名不合法（只允许 [A-Za-z0-9._-]）: " + module;
            }
            return false;
        }
        std::error_code file_code;
        for (const auto& file_entry : fs::directory_iterator(module_entry.path(), file_code)) {
            if (file_code) {
                if (error != nullptr) {
                    *error = "遍历 " + module_entry.path().string() + " 失败: " + file_code.message();
                }
                return false;
            }
            if (!file_entry.is_regular_file()) {
                continue;
            }
            const std::string name = file_entry.path().filename().string();
            const std::size_t suffix_length = std::strlen(kIniSuffix);
            if (name.size() <= suffix_length ||
                name.compare(name.size() - suffix_length, suffix_length, kIniSuffix) != 0) {
                continue;  // `.tmp` 等非 section 文件
            }
            const std::string section = name.substr(0, name.size() - suffix_length);
            if (!IsSafeName(section)) {
                if (error != nullptr) {
                    *error = "section 文件名不合法（只允许 [A-Za-z0-9._-]）: " + name;
                }
                return false;
            }
            IniFile ini;  // step3
            std::string load_error;
            if (!ini.Load(file_entry.path().string(), &load_error)) {
                if (error != nullptr) {
                    *error = "解析 " + file_entry.path().string() + " 失败: " + load_error;
                }
                return false;
            }
            for (const IniFile::Entry& item : ini.Entries()) {  // step4
                entries->push_back(detail::TreeEntry{module, section, item.key, item.value});
            }
        }
    }
    return true;
}

/// 内容指纹（FNV-1a 64；字段间插入分隔符，避免拼接歧义）。
std::uint64_t ComputeStamp(const std::vector<detail::TreeEntry>& entries) {
    std::uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](std::string_view text) {
        for (const char character : text) {
            hash ^= static_cast<std::uint8_t>(character);
            hash *= 1099511628211ull;
        }
        hash ^= 0xffu;
        hash *= 1099511628211ull;
    };
    for (const detail::TreeEntry& entry : entries) {
        mix(entry.module);
        mix(entry.section);
        mix(entry.key);
        mix(entry.value);
    }
    return hash;
}

/// 渲染键值行（值走与 `DumpIni` 相同的 `\xHH` 转义）。
std::string RenderKeyValue(const std::string& key, const std::string& value) {
    std::string line = key;
    line += " = ";
    line += EscapeIniValue(value);
    return line;
}

#if defined(__linux__)
/// 目录 watch 关心的事件：条目创建/移入/移出/删除（外加 `IN_ONLYDIR` 约束）。
/// @note inotify 的**目录** watch **不会**上报子文件的内容修改（`IN_MODIFY`/
///       `IN_CLOSE_WRITE` 只在 watch 文件本身时才有），所以每个 `.ini` 文件
///       还要单独 add_watch —— 否则「运维直接编辑某个 section 文件」收不到事件，
///       只有「写临时文件再 rename」的原子替换才能被目录 watch 看到。
constexpr std::uint32_t kDirectoryMask = IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM |
                                         IN_DELETE | IN_ONLYDIR;

/// 文件 watch 关心的事件：内容写入/关闭写/属性/自删除/自移动。
constexpr std::uint32_t kFileMask = IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB |
                                    IN_DELETE_SELF | IN_MOVE_SELF;

/**
 * @brief 建立 inotify 监听：根目录 + 每个 module 目录 + 每个 section 文件。
 * @return fd（>=0）或 -1（error 已写）。
 * @note 布局约定是 `config/<module>/<section>.ini`，只监听这两层；新增的
 *       module 目录/文件由 `WatchLoop` 在收到 CREATE/MOVED_TO 后重建 watch。
 */
int SetupInotify(const std::string& root, std::string* error) {
    const int descriptor = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (descriptor < 0) {
        if (error != nullptr) {
            *error = "inotify_init1 失败（errno=" + std::to_string(errno) + "）";
        }
        return -1;
    }
    if (::inotify_add_watch(descriptor, root.c_str(), kDirectoryMask) < 0) {
        if (error != nullptr) {
            *error = "inotify_add_watch(" + root + ") 失败（errno=" +
                     std::to_string(errno) + "）";
        }
        ::close(descriptor);
        return -1;
    }
    const std::size_t suffix_length = std::strlen(kIniSuffix);
    std::error_code code;
    for (const auto& module_entry : fs::directory_iterator(root, code)) {
        if (code || !module_entry.is_directory()) {
            continue;
        }
        const std::string module_directory = module_entry.path().string();
        ::inotify_add_watch(descriptor, module_directory.c_str(), kDirectoryMask);
        std::error_code file_code;
        for (const auto& file_entry : fs::directory_iterator(module_entry.path(), file_code)) {
            if (file_code || !file_entry.is_regular_file()) {
                continue;
            }
            const std::string name = file_entry.path().filename().string();
            if (name.size() <= suffix_length ||
                name.compare(name.size() - suffix_length, suffix_length, kIniSuffix) != 0) {
                continue;
            }
            ::inotify_add_watch(descriptor, file_entry.path().c_str(), kFileMask);
        }
    }
    return descriptor;
}
#endif

}  // namespace

// ===========================================================================
// detail::DirectoryTree
// ===========================================================================

std::shared_ptr<const detail::DirectoryTree> detail::DirectoryTree::Build(
    std::vector<TreeEntry> entries) {
    auto tree = std::make_shared<DirectoryTree>();
    // step1: 排序 —— 让「读 → 写」结果与输入顺序无关，也便于相邻去重
    std::stable_sort(entries.begin(), entries.end(),
                     [](const TreeEntry& left, const TreeEntry& right) {
                         if (left.module != right.module) return left.module < right.module;
                         if (left.section != right.section) return left.section < right.section;
                         return left.key < right.key;
                     });
    // step2: 去重（相同三键后者覆盖前者；stable_sort 保留输入相对顺序）
    std::vector<TreeEntry> unique;
    unique.reserve(entries.size());
    for (TreeEntry& entry : entries) {
        if (!unique.empty() && unique.back().module == entry.module &&
            unique.back().section == entry.section && unique.back().key == entry.key) {
            unique.back() = std::move(entry);
        } else {
            unique.push_back(std::move(entry));
        }
    }
    tree->m_entries = std::move(unique);
    // step3: 按 module / section 分组建索引（值只存一份，索引只存下标）
    std::size_t index = 0;
    while (index < tree->m_entries.size()) {
        const std::string& module = tree->m_entries[index].module;
        ModuleSlot module_slot;
        while (index < tree->m_entries.size() &&
               tree->m_entries[index].module == module) {
            const std::string& section = tree->m_entries[index].section;
            SectionSlot section_slot;
            while (index < tree->m_entries.size() &&
                   tree->m_entries[index].module == module &&
                   tree->m_entries[index].section == section) {
                section_slot.keys.PushBack(tree->m_entries[index].key,
                                           static_cast<std::uint32_t>(index));
                ++index;
            }
            section_slot.keys.Freeze();
            module_slot.sections.PushBack(section,
                                          static_cast<std::uint32_t>(tree->m_sections.size()));
            tree->m_sections.push_back(std::move(section_slot));
        }
        module_slot.sections.Freeze();
        tree->m_module_lookup.PushBack(module,
                                       static_cast<std::uint32_t>(tree->m_modules.size()));
        tree->m_modules.push_back(std::move(module_slot));
    }
    tree->m_module_lookup.Freeze();
    // step4: 内容指纹（监听用它判断「磁盘真的变了吗」）
    tree->m_stamp = ComputeStamp(tree->m_entries);
    return tree;
}

// ===========================================================================
// DirectorySnapshot
// ===========================================================================

std::string DirectorySnapshot::Get(std::string_view module, std::string_view section,
                                   std::string_view key, std::string fallback) const {
    const detail::DirectoryTree* tree = m_tree.get();
    if (tree == nullptr) {
        return fallback;
    }
    const std::string* value = tree->Find(module, section, key);
    return value != nullptr ? *value : std::move(fallback);
}

bool DirectorySnapshot::TryGet(std::string_view module, std::string_view section,
                               std::string_view key, std::string* value) const {
    if (value == nullptr) {
        return false;
    }
    const detail::DirectoryTree* tree = m_tree.get();
    if (tree == nullptr) {
        return false;
    }
    const std::string* found = tree->Find(module, section, key);
    if (found == nullptr) {
        return false;
    }
    *value = *found;
    return true;
}

bool DirectorySnapshot::Has(std::string_view module, std::string_view section,
                            std::string_view key) const {
    const detail::DirectoryTree* tree = m_tree.get();
    return tree != nullptr && tree->Has(module, section, key);
}

std::uint64_t DirectorySnapshot::stamp() const noexcept {
    const detail::DirectoryTree* tree = m_tree.get();
    return tree != nullptr ? tree->stamp() : 0;
}

std::size_t DirectorySnapshot::size() const noexcept {
    const detail::DirectoryTree* tree = m_tree.get();
    return tree != nullptr ? tree->size() : 0;
}

// ===========================================================================
// DirectoryConfig
// ===========================================================================

const char* ConfigModeName(ConfigMode mode) noexcept {
    switch (mode) {
        case ConfigMode::kUnopened:
            return "kUnopened";
        case ConfigMode::kFile:
            return "kFile";
        case ConfigMode::kDirectory:
            return "kDirectory";
    }
    return "unknown";
}

DirectoryConfig::DirectoryConfig() = default;
DirectoryConfig::DirectoryConfig(Options options) : m_options(std::move(options)) {}

DirectoryConfig::~DirectoryConfig() { StopWatch(); }

std::string DirectoryConfig::CompileTimeProjectRoot() {
#ifdef GO2CPP_PROJECT_ROOT
    return std::string(GO2CPP_PROJECT_ROOT);
#else
    return std::string();
#endif
}

std::string DirectoryConfig::Root() const {
    std::lock_guard<std::mutex> lock(m_write_mutex);
    return m_root;
}

std::string DirectoryConfig::LastError() const {
    std::lock_guard<std::mutex> lock(m_error_mutex);
    return m_last_error;
}

void DirectoryConfig::RecordError(const std::string& message) const {
    std::lock_guard<std::mutex> lock(m_error_mutex);
    m_last_error = message;
}

bool DirectoryConfig::IsSafeComponent(std::string_view name) noexcept {
    return IsSafeName(name);
}

/**
 * @brief 打开配置来源（只能成功一次）。
 *
 * ## 步骤
 * step1. 已 Open 过 → 明确报错（模式固定，设计约束 3）；
 * step2. 空路径 → 目录模式：`Options::root_override` 或编译期
 *        `GO2CPP_PROJECT_ROOT`，拼上 `/config`，按需创建；
 * step3. 非空路径：存在且是文件 → 文件模式；存在且是目录 → 目录模式；
 *        不存在且以 `.ini` 结尾 → 报错（文件模式的源文件必须存在）；
 *        否则按目录创建（`create_if_missing`）；
 * step4. 转入 `OpenDirectory`/`OpenFile`；任一步失败都不改已有状态。
 */
bool DirectoryConfig::Open(const std::string& path, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    std::lock_guard<std::mutex> lock(m_write_mutex);
    const ConfigMode mode = m_mode.load(std::memory_order_acquire);
    if (mode != ConfigMode::kUnopened) {  // step1
        const std::string message =
            "模式已固定为 " + std::string(ConfigModeName(mode)) +
            "（Open 只能成功一次；需要换模式请新建 DirectoryConfig 实例）";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    if (path.empty()) {  // step2
        std::string project_root = m_options.root_override;
        if (project_root.empty()) {
            project_root = CompileTimeProjectRoot();
        }
        if (project_root.empty()) {
            const std::string message =
                "GO2CPP_PROJECT_ROOT 未定义且 Options::root_override 为空："
                "无法确定默认 config 根；请用 CMake 的 GO2CPP_PROJECT_ROOT 或显式指定路径";
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
        const std::string root = JoinPath(project_root, kConfigDirName);
        if (m_options.create_if_missing) {
            std::error_code code;
            fs::create_directories(root, code);
        }
        return OpenDirectory(root, error);
    }
    std::error_code code;  // step3
    const bool exists = fs::exists(path, code);
    if (exists) {
        if (fs::is_directory(path, code)) {
            return OpenDirectory(path, error);
        }
        return OpenFile(path, error);
    }
    const std::size_t suffix_length = std::strlen(kIniSuffix);
    const bool looks_like_file =
        path.size() > suffix_length &&
        path.compare(path.size() - suffix_length, suffix_length, kIniSuffix) == 0;
    if (looks_like_file) {
        const std::string message = "配置文件不存在: " + path;
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    if (m_options.create_if_missing) {
        fs::create_directories(path, code);
        if (!fs::is_directory(path, code)) {
            const std::string message = "配置目录不存在且无法创建: " + path;
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    }
    return OpenDirectory(path, error);  // step4
}

bool DirectoryConfig::OpenDirectory(const std::string& root, std::string* error) {
    std::error_code code;
    if (!fs::is_directory(root, code)) {
        if (m_options.create_if_missing) {
            fs::create_directories(root, code);
        }
        if (!fs::is_directory(root, code)) {
            const std::string message = "配置目录不存在且无法创建: " + root;
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    }
    // 崩溃残留清理（<root>.new / <root>.old / *.tmp）
    std::string cleanup_error;
    CleanupStale(root, &cleanup_error);
    std::vector<detail::TreeEntry> entries;
    if (!ReadTreeOnDisk(root, &entries, error)) {
        RecordError(error != nullptr ? *error : std::string("读取配置目录失败"));
        return false;
    }
    auto tree = detail::DirectoryTree::Build(std::move(entries));
    m_root = root;
    m_mode.store(ConfigMode::kDirectory, std::memory_order_release);
    m_store.Store(std::move(tree));
    return true;
}

bool DirectoryConfig::OpenFile(const std::string& file, std::string* error) {
    IniFile ini;
    std::string load_error;
    if (!ini.Load(file, &load_error)) {
        const std::string message = "读取配置文件失败: " + file + "（" + load_error + "）";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    std::vector<detail::TreeEntry> entries;
    for (const IniFile::Entry& item : ini.Entries()) {
        entries.push_back(detail::TreeEntry{std::string(), item.section, item.key, item.value});
    }
    auto tree = detail::DirectoryTree::Build(std::move(entries));
    m_root = file;
    m_mode.store(ConfigMode::kFile, std::memory_order_release);
    m_store.Store(std::move(tree));
    return true;
}

DirectorySnapshot DirectoryConfig::Acquire() const {
    return DirectorySnapshot(m_store.acquire());
}

std::uint64_t DirectoryConfig::Version() const noexcept {
    return m_store.version();
}

std::size_t DirectoryConfig::Size() const {
    const std::shared_ptr<const detail::DirectoryTree> snapshot = m_store.acquire();
    return snapshot ? snapshot->size() : 0;
}

std::string DirectoryConfig::GetLegacy(const std::string& section,
                                       const std::string& key,
                                       std::string fallback) const {
    if (Mode() == ConfigMode::kDirectory) {
        // 目录树有 module 维度：单凭 section 无法唯一定位，猜测会读错配置。
        m_deprecated_calls.fetch_add(1, std::memory_order_relaxed);
        RecordError("GetLegacy 在目录模式下不可用：请改用 Get(module, section, key)");
        return fallback;
    }
    return Get(std::string_view(), section, key, std::move(fallback));
}

// ---------------------------------------------------------------------------
// 写路径
// ---------------------------------------------------------------------------

bool DirectoryConfig::WriteTree(const std::string& new_root,
                                const std::vector<detail::TreeEntry>& entries,
                                std::string* error) const {
    // step1: 清空目标目录（可能残留上次失败的新树）
    std::string cleanup_error;
    RemoveTree(new_root, &cleanup_error);
    std::error_code code;
    fs::create_directories(new_root, code);
    if (!fs::is_directory(new_root, code)) {
        if (error != nullptr) {
            *error = "创建 " + new_root + " 失败: " + code.message();
        }
        return false;
    }
    // step2: 按 module/section 分组写文件（entries 已排序）
    std::size_t index = 0;
    while (index < entries.size()) {
        const std::string& module = entries[index].module;
        const std::string module_directory = JoinPath(new_root, module);
        std::error_code create_code;
        fs::create_directories(module_directory, create_code);
        if (!fs::is_directory(module_directory, create_code)) {
            if (error != nullptr) {
                *error = "创建 " + module_directory + " 失败: " + create_code.message();
            }
            return false;
        }
        while (index < entries.size() && entries[index].module == module) {
            const std::string& section = entries[index].section;
            std::vector<std::string> lines;
            while (index < entries.size() && entries[index].module == module &&
                   entries[index].section == section) {
                lines.push_back(RenderKeyValue(entries[index].key, entries[index].value));
                ++index;
            }
            const std::string path =
                JoinPath(module_directory, section + std::string(kIniSuffix));
            if (!WriteFileAtomically(path, RenderSectionFile(module, section, lines), error)) {
                return false;
            }
        }
    }
    return true;
}

namespace {

/// 条目字典序（module, section, key）。
bool LessEntry(const detail::TreeEntry& left, const detail::TreeEntry& right) {
    if (left.module != right.module) return left.module < right.module;
    if (left.section != right.section) return left.section < right.section;
    return left.key < right.key;
}

/// 两条目是否同一个键（module/section/key）。
bool SameKey(const detail::TreeEntry& left, const detail::TreeEntry& right) {
    return left.module == right.module && left.section == right.section &&
           left.key == right.key;
}

}  // namespace

/**
 * @brief 提交一次写事务（调用方必须持有 `m_write_mutex`）。
 *
 * ## 步骤
 * step1. 写 `<root>.new/` 完整新树（每文件 `.tmp` + 原子改名）；
 * step2. 重新解析 `<root>.new/` 并与预期条目逐项比对 —— 任一文件解析失败
 *        或内容不符 → 删残留、返回 false（旧目录与旧快照都不动）；
 * step3. 目录级替换（`RENAME_EXCHANGE` 或两阶段 rename）；
 * step4. 构建新快照、算差异、`Store()` 原子切换（读者要么全旧要么全新）；
 * step5. 唤醒监听线程重建 watch（`RENAME_EXCHANGE` 换了根目录的 inode）。
 */
bool DirectoryConfig::Commit(std::vector<detail::TreeEntry> entries, std::string* error) {
    // step0: 归一化（排序 + 去重）。`Set` 把新键追加到条目末尾，不满足字典序；
    // 校验阶段读回的条目是排序的 —— 不先归一化会把正确写出的树误判成「不一致」。
    std::stable_sort(entries.begin(), entries.end(), LessEntry);
    entries.erase(std::unique(entries.begin(), entries.end(), SameKey), entries.end());
    const std::string root = m_root;
    const std::string new_root = root + kNewSuffix;
    if (!WriteTree(new_root, entries, error)) {  // step1
        std::string ignored;
        RemoveTree(new_root, &ignored);
        return false;
    }
    std::vector<detail::TreeEntry> verified;  // step2
    if (!ReadTreeOnDisk(new_root, &verified, error)) {
        std::string ignored;
        RemoveTree(new_root, &ignored);
        return false;
    }
    std::stable_sort(verified.begin(), verified.end(), LessEntry);
    verified.erase(std::unique(verified.begin(), verified.end(), SameKey), verified.end());
    bool identical = entries.size() == verified.size();
    for (std::size_t index = 0; identical && index < entries.size(); ++index) {
        identical = entries[index].module == verified[index].module &&
                    entries[index].section == verified[index].section &&
                    entries[index].key == verified[index].key &&
                    entries[index].value == verified[index].value;
    }
    if (!identical) {
        if (error != nullptr) {
            *error = "写出的新树与预期不一致（校验失败），已放弃本次更新";
        }
        std::string ignored;
        RemoveTree(new_root, &ignored);
        return false;
    }
    if (!ReplaceDirectory(root, new_root, error)) {  // step3
        std::string ignored;
        RemoveTree(new_root, &ignored);
        return false;
    }
    auto tree = detail::DirectoryTree::Build(std::move(entries));  // step4
    const std::shared_ptr<const detail::DirectoryTree> previous = m_store.acquire();
    ConfigChangeBatch changes;
    if (previous) {
        changes = Diff(*previous, *tree);
    }
    Publish(std::move(tree), &changes);
    m_wake.Notify();  // step5
    return true;
}

bool DirectoryConfig::Set(std::string_view module, std::string_view section,
                          std::string_view key, std::string_view value,
                          std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (Mode() != ConfigMode::kDirectory) {
        const std::string message =
            Mode() == ConfigMode::kUnopened
                ? "配置尚未 Open"
                : "文件模式不支持 Set（旧写入口是 Config::SaveToFile）";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    if (!IsSafeName(module) || !IsSafeName(section)) {
        const std::string message = "module/section 名不合法（只允许 [A-Za-z0-9._-]）";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    if (key.empty() || key.size() > 256) {
        const std::string message = "键名为空或过长（上限 256 字节）";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_write_mutex);
    std::vector<detail::TreeEntry> entries;
    {
        const std::shared_ptr<const detail::DirectoryTree> snapshot = m_store.acquire();
        if (snapshot) {
            entries = snapshot->entries();
        }
    }
    detail::TreeEntry changed{std::string(module), std::string(section), std::string(key),
                              std::string(value)};
    bool replaced = false;
    for (detail::TreeEntry& entry : entries) {
        if (SameKey(entry, changed)) {
            entry.value = changed.value;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        entries.push_back(std::move(changed));
    }
    return Commit(std::move(entries), error);
}

bool DirectoryConfig::SetMany(const std::vector<detail::TreeEntry>& changes,
                              std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (Mode() != ConfigMode::kDirectory) {
        const std::string message =
            Mode() == ConfigMode::kUnopened ? "配置尚未 Open"
                                           : "文件模式不支持 SetMany";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    for (const detail::TreeEntry& change : changes) {
        if (!IsSafeName(change.module) || !IsSafeName(change.section)) {
            const std::string message = "module/section 名不合法（只允许 [A-Za-z0-9._-]）";
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
        if (change.key.empty() || change.key.size() > 256) {
            const std::string message = "键名为空或过长（上限 256 字节）";
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    }
    std::lock_guard<std::mutex> lock(m_write_mutex);
    std::map<std::tuple<std::string, std::string, std::string>, std::string> table;
    {
        const std::shared_ptr<const detail::DirectoryTree> snapshot = m_store.acquire();
        if (snapshot) {
            for (const detail::TreeEntry& entry : snapshot->entries()) {
                table[std::make_tuple(entry.module, entry.section, entry.key)] = entry.value;
            }
        }
    }
    for (const detail::TreeEntry& change : changes) {
        table[std::make_tuple(change.module, change.section, change.key)] = change.value;
    }
    std::vector<detail::TreeEntry> entries;
    entries.reserve(table.size());
    for (auto& item : table) {
        entries.push_back(detail::TreeEntry{std::get<0>(item.first), std::get<1>(item.first),
                                            std::get<2>(item.first), std::move(item.second)});
    }
    return Commit(std::move(entries), error);
}

bool DirectoryConfig::SyncFromDisk(bool force, std::string* error) {
    const ConfigMode mode = Mode();
    if (mode == ConfigMode::kUnopened) {
        if (error != nullptr) {
            *error = "配置尚未 Open";
        }
        return false;
    }
    const std::string root = m_root;
    std::vector<detail::TreeEntry> entries;
    if (mode == ConfigMode::kFile) {
        IniFile ini;
        std::string load_error;
        if (!ini.Load(root, &load_error)) {
            RecordError(load_error);
            if (error != nullptr) {
                *error = load_error;
            }
            return false;
        }
        for (const IniFile::Entry& item : ini.Entries()) {
            entries.push_back(detail::TreeEntry{std::string(), item.section, item.key, item.value});
        }
    } else {
        std::string read_error;
        if (!ReadTreeOnDisk(root, &entries, &read_error)) {
            RecordError(read_error);
            if (error != nullptr) {
                *error = read_error;
            }
            return false;
        }
    }
    auto tree = detail::DirectoryTree::Build(std::move(entries));
    const std::shared_ptr<const detail::DirectoryTree> current = m_store.acquire();
    if (!force && current && current->stamp() == tree->stamp()) {
        return true;  // 内容未变：不发布（版本号不前进，避免回调风暴）
    }
    ConfigChangeBatch changes;
    if (current) {
        changes = Diff(*current, *tree);
    }
    Publish(std::move(tree), &changes);
    return true;
}

bool DirectoryConfig::Reload(std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (!IsOpen()) {
        const std::string message = "配置尚未 Open";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_write_mutex);
    return SyncFromDisk(true, error);
}

void DirectoryConfig::Publish(std::shared_ptr<const detail::DirectoryTree> tree,
                              const ConfigChangeBatch* changes) {
    m_store.Store(std::move(tree));
    if (changes == nullptr || changes->empty() || !m_callback) {
        return;
    }
    // 回调在锁外执行：允许回调里 Get/Acquire/Version（无锁），也允许它读磁盘。
    const ChangeCallback callback = m_callback;
    try {
        callback(*changes);
    } catch (...) {
        // 单个回调抛异常不能终止监听线程（与 Config 的监听器隔离策略一致）
    }
}

ConfigChangeBatch DirectoryConfig::Diff(const detail::DirectoryTree& before,
                                        const detail::DirectoryTree& after) {
    using Key = std::tuple<std::string, std::string, std::string>;
    std::map<Key, std::string> previous;
    for (const detail::TreeEntry& entry : before.entries()) {
        previous[std::make_tuple(entry.module, entry.section, entry.key)] = entry.value;
    }
    std::map<std::tuple<std::string, std::string>, std::set<std::string>> changed;
    for (const detail::TreeEntry& entry : after.entries()) {
        const Key key = std::make_tuple(entry.module, entry.section, entry.key);
        const auto found = previous.find(key);
        if (found == previous.end() || found->second != entry.value) {
            changed[std::make_tuple(entry.module, entry.section)].insert(entry.key);
        }
    }
    for (const auto& item : previous) {
        if (!after.Has(std::get<0>(item.first), std::get<1>(item.first),
                       std::get<2>(item.first))) {
            changed[std::make_tuple(std::get<0>(item.first), std::get<1>(item.first))]
                .insert(std::get<2>(item.first));
        }
    }
    ConfigChangeBatch batch;
    batch.reserve(changed.size());
    for (auto& item : changed) {
        ConfigChange change;
        change.module = std::get<0>(item.first);
        change.section = std::get<1>(item.first);
        change.keys.assign(item.second.begin(), item.second.end());
        batch.push_back(std::move(change));
    }
    return batch;
}

// ---------------------------------------------------------------------------
// 监听
// ---------------------------------------------------------------------------

bool DirectoryConfig::Watch(ChangeCallback callback, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (!IsOpen()) {
        const std::string message = "配置尚未 Open，不能 Watch";
        RecordError(message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    StopWatch();  // 幂等；保证没有旧线程在读 m_callback
    if (!m_wake.valid()) {
        std::string open_error;
        if (!m_wake.Open(&open_error)) {
            const std::string message = "创建监听唤醒事件失败: " + open_error;
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        std::string sync_error;
        SyncFromDisk(false, &sync_error);  // 启动前先对齐磁盘（失败不阻止监听）
        if (!sync_error.empty()) {
            RecordError(sync_error);
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_watch_lifecycle_mutex);
        m_callback = std::move(callback);
        {
            std::lock_guard<std::mutex> ready_lock(m_ready_mutex);
            m_ready = false;
            m_ready_ok = false;
            m_ready_error.clear();
        }
        m_watching.store(true, std::memory_order_release);
        m_watcher = std::thread(&DirectoryConfig::WatchLoop, this);
    }
    // 等待监听线程建立平台 watch：`Watch()` 返回即「已就绪」是调用方契约，
    // 否则紧接着的第一次外部写入会丢事件。
    {
        std::unique_lock<std::mutex> ready_lock(m_ready_mutex);
        m_ready_cv.wait_for(ready_lock, std::chrono::seconds(2),
                            [this]() { return m_ready; });
        if (!m_ready || !m_ready_ok) {
            const std::string message =
                m_ready_error.empty() ? std::string("监听后端启动超时") : m_ready_error;
            ready_lock.unlock();
            StopWatch();
            RecordError(message);
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    }
    return true;
}

void DirectoryConfig::StopWatch() {
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(m_watch_lifecycle_mutex);
        m_watching.store(false, std::memory_order_release);
        if (!m_watcher.joinable()) {
            return;
        }
        worker = std::move(m_watcher);
    }
    m_wake.Notify();  // 唤醒 poll / WaitForMultipleObjects
    worker.join();
}

/**
 * @brief 监听线程主体（inotify / ReadDirectoryChangesW + 50ms 防抖）。
 *
 * ## 步骤
 * step1. 建立监听（Linux：inotify 监听根 + 各 module 目录；Windows：目录句柄）；
 * step2. 等事件或防抖到期；
 * step3. 事件到来 → 标记 dirty 并刷新「最后事件时间」；目录级变化（新 module、
 *        或根目录被 `RENAME_EXCHANGE` 换掉）→ 重建 watch；
 * step4. 静默满 `debounce` → 做一次**全量一致性校验**（读整棵树 + 比指纹），
 *        真的有变化才发布新快照。
 *
 * ## 为什么必须重建 watch
 * inotify 的 watch 绑定 inode。`RENAME_EXCHANGE` 把 `<root>` 换成新目录后，
 * 旧 watch 跟着被移走的旧 inode，新目录收不到任何事件；`Set` 成功后
 * `m_wake.Notify()` 就是为了让本线程立刻重建。
 */
void DirectoryConfig::WatchLoop() {
#if defined(_WIN32)
    // ---- Windows：ReadDirectoryChangesW（子树、重叠 I/O） ----
    const std::string root = m_root;
    HANDLE directory = ::CreateFileA(
        root.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (directory == INVALID_HANDLE_VALUE) {
        const std::string message =
            "CreateFile(" + root + ") 失败: " + std::to_string(::GetLastError());
        RecordError(message);
        {
            std::lock_guard<std::mutex> ready_lock(m_ready_mutex);
            m_ready = true;
            m_ready_ok = false;
            m_ready_error = message;
        }
        m_ready_cv.notify_all();
        m_watching.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<std::mutex> ready_lock(m_ready_mutex);
        m_ready = true;
        m_ready_ok = true;
    }
    m_ready_cv.notify_all();
    HANDLE read_event = ::CreateEventA(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED overlapped{};
    overlapped.hEvent = read_event;
    std::vector<char> buffer(64 * 1024);
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                         FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE |
                         FILE_NOTIFY_CHANGE_CREATION;
    const auto debounce = m_options.debounce.count() > 0 ? m_options.debounce
                                                         : std::chrono::milliseconds(50);
    bool dirty = false;
    bool pending = false;
    auto dirty_since = std::chrono::steady_clock::now();
    while (m_watching.load(std::memory_order_acquire)) {
        if (!pending) {
            ::ResetEvent(read_event);
            if (::ReadDirectoryChangesW(directory, buffer.data(),
                                        static_cast<DWORD>(buffer.size()), TRUE, filter,
                                        nullptr, &overlapped, nullptr) == 0) {
                RecordError("ReadDirectoryChangesW 失败: " +
                            std::to_string(::GetLastError()));
                break;
            }
            pending = true;
        }
        int timeout_ms = 100;
        if (dirty) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - dirty_since)
                                     .count();
            timeout_ms = elapsed >= debounce.count()
                             ? 0
                             : static_cast<int>(debounce.count() - elapsed);
        }
        HANDLE handles[2] = {read_event,
                             reinterpret_cast<HANDLE>(m_wake.NativeHandle())};
        const DWORD waited =
            ::WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(timeout_ms));
        const auto now = std::chrono::steady_clock::now();
        if (waited == WAIT_OBJECT_0) {
            DWORD transferred = 0;
            ::GetOverlappedResult(directory, &overlapped, &transferred, FALSE);
            pending = false;
            dirty = true;
            dirty_since = now;
        } else if (waited == WAIT_OBJECT_0 + 1) {
            m_wake.Drain();
            dirty = true;
            dirty_since = now;
        } else if (waited != WAIT_TIMEOUT) {
            break;
        }
        if (dirty && now - dirty_since >= debounce) {
            dirty = false;
            std::lock_guard<std::mutex> lock(m_write_mutex);
            std::string sync_error;
            if (!SyncFromDisk(false, &sync_error)) {
                RecordError(sync_error);
            }
        }
    }
    if (pending) {
        ::CancelIoEx(directory, &overlapped);
    }
    ::CloseHandle(read_event);
    ::CloseHandle(directory);
#else
    // ---- Linux（及其他 POSIX）：inotify + poll ----
    const std::string root = m_root;
    std::string setup_error;
    m_watch_handle = SetupInotify(root, &setup_error);
    if (m_watch_handle < 0) {
        RecordError(setup_error);
        {
            std::lock_guard<std::mutex> ready_lock(m_ready_mutex);
            m_ready = true;
            m_ready_ok = false;
            m_ready_error = setup_error;
        }
        m_ready_cv.notify_all();
        m_watching.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<std::mutex> ready_lock(m_ready_mutex);
        m_ready = true;
        m_ready_ok = true;
    }
    m_ready_cv.notify_all();
    int descriptor = static_cast<int>(m_watch_handle);
    const auto debounce = m_options.debounce.count() > 0 ? m_options.debounce
                                                         : std::chrono::milliseconds(50);
    bool dirty = false;
    bool rebuild = false;
    auto dirty_since = std::chrono::steady_clock::now();
    char buffer[8192];
    while (m_watching.load(std::memory_order_acquire)) {
        int timeout_ms = 100;
        if (dirty) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - dirty_since)
                                     .count();
            timeout_ms = elapsed >= debounce.count()
                             ? 0
                             : static_cast<int>(debounce.count() - elapsed);
        }
        struct pollfd descriptors[2];
        descriptors[0].fd = descriptor;
        descriptors[0].events = POLLIN;
        descriptors[0].revents = 0;
        descriptors[1].fd = static_cast<int>(m_wake.NativeHandle());
        descriptors[1].events = POLLIN;
        descriptors[1].revents = 0;
        const int ready = ::poll(descriptors, 2, timeout_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            RecordError("poll 失败（errno=" + std::to_string(errno) + "）");
            break;
        }
        bool got_event = false;
        if ((descriptors[1].revents & POLLIN) != 0) {
            m_wake.Drain();
            got_event = true;   // Set/Reload 已发布：重建 watch + 校验磁盘
            rebuild = true;
        }
        if ((descriptors[0].revents & POLLIN) != 0) {
            for (;;) {
                const ssize_t length = ::read(descriptor, buffer, sizeof(buffer));
                if (length <= 0) {
                    break;
                }
                std::size_t offset = 0;
                while (offset + sizeof(struct inotify_event) <=
                       static_cast<std::size_t>(length)) {
                    const auto* event =
                        reinterpret_cast<const struct inotify_event*>(buffer + offset);
                    if ((event->mask & IN_ISDIR) != 0 &&
                        (event->mask & (IN_CREATE | IN_MOVED_TO)) != 0) {
                        rebuild = true;  // 新 module 目录：补 watch
                    }
                    offset += sizeof(struct inotify_event) + event->len;
                }
            }
            got_event = true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (got_event) {
            dirty = true;
            dirty_since = now;
        }
        if (rebuild) {
            rebuild = false;
            ::close(descriptor);
            m_watch_handle = -1;
            std::string rebuild_error;
            descriptor = SetupInotify(root, &rebuild_error);
            if (descriptor < 0) {
                RecordError(rebuild_error);
                break;
            }
            m_watch_handle = descriptor;
        }
        if (dirty && now - dirty_since >= debounce) {
            dirty = false;
            std::lock_guard<std::mutex> lock(m_write_mutex);
            std::string sync_error;
            if (!SyncFromDisk(false, &sync_error)) {
                RecordError(sync_error);  // 半个文件：保留旧快照，等下次事件
            }
        }
    }
    if (descriptor >= 0) {
        ::close(descriptor);
    }
    m_watch_handle = -1;
#endif
}

}  // namespace go2cpp::config
