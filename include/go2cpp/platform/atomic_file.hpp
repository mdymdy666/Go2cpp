/**
 * @file atomic_file.hpp
 * @brief 跨平台「原子文件操作」——`rename` / `unlink` 的契约差异封装。
 *
 * ## 契约差异（**Windows 上最容易踩的两个坑**）
 * | 操作 | Linux（POSIX） | Windows | 差异 |
 * |---|---|---|---|
 * | `rename(from, to)` | **目标存在时直接覆盖**（原子） | **目标存在时失败**（`ERROR_ALREADY_EXISTS`） | **必须用 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`** |
 * | `unlink(path)` | 打开中的文件**也能删**（目录项移除，inode 延后释放） | **打开中的文件删不掉**（`ERROR_SHARING_VIOLATION`） | 打开时需 `FILE_SHARE_DELETE`，否则轮转/清理会失败 |
 *
 * ## 对本项目的影响
 * - **WAL/SST 的「写临时文件 → rename 覆盖」**：Windows 上 `::rename` 会失败 → 必须用 `AtomicRename`；
 * - **日志轮转的「unlink 旧文件」**：Windows 上如果日志文件还被打开 → 删不掉 → `DeleteFileIfExists` 返回失败，调用方需**重试或延后**；
 * - **崩溃一致性**：`MoveFileExW` 在 NTFS 上是**元数据原子**（不是数据原子）——数据必须先 `FlushFileBuffers`。
 *
 * 详见 `docs/reports/cross-platform-syscall-audit.md`（TOP6）。
 *
 * ## 错误形态（Loose API 示范模块）
 * 每个会失败的文件操作都提供**两种调用形态**（同一个函数声明的严格/宽松用法，
 * 原因见 `docs/modules/loose-api.md` §2）：
 * - **严格**：传 `&err`，失败必须检查 `err->Code()`；
 * - **宽松**：省略 `err` 或显式传 `nullptr`，失败只返回 `false`，**不产生任何诊断**。
 *
 * 旧 `int* error` 形态**保留**（不破坏既有调用方），内部只保留一份平台逻辑；
 * `ErrorPtr` 入口在 `err == nullptr` 时短路，不构造错误对象。
 */
#pragma once

#include "go2cpp/error/error.hpp"

#include <cstddef>
#include <string>

namespace go2cpp::platform {

/**
 * @brief 原子地把 `from` 重命名为 `to`（目标已存在时**覆盖**）。
 *
 * @param from [in] 源路径（UTF-8）；必须存在。借用，函数返回后不再引用。
 * @param to   [in] 目标路径（UTF-8）；可已存在（会被覆盖）。借用，函数返回后不再引用。
 *             **目标为目录时一定失败**（POSIX `EISDIR` / Windows
 *             `ERROR_DIRECTORY`，两平台都映射 `kInvalidArgument`）——本函数
 *             只改名文件，不会用文件覆盖目录。
 * @param err  [out] 失败原因出口；**可为 `nullptr`（宽松用法，见下）**。
 *             严格用法传 `&err`：失败时写入非空 `go2cpp::error::ErrorPtr`
 *             （`Code()` 已按 errno / `GetLastError` 映射为公共错误码），
 *             成功时**置空**（释放调用方持有的旧错误）。
 *             宽松用法传 `nullptr`：失败时**不构造错误对象**，只返回 `false`
 *             （`err == nullptr`，失败原因被丢弃）。
 * @return
 * - `true`：原子改名已完成——调用方可以认为目标路径已可读；
 * - `false`：改名未完成——严格用法下 `err` 非空，调用方**必须**检查
 *   `Code()` 并决定重试/上报；宽松用法下调用方明确表示不关心原因。
 *
 * ## 严格用法（业务路径必须这样写）
 * ```cpp
 * go2cpp::error::ErrorPtr err;
 * if (!platform::AtomicRename(from, to, &err)) {
 *     LOG(ERROR) << "rename failed: " << err->Code() << " " << err->Message();
 * }
 * ```
 *
 * ## ⚠️ Loose API
 * **传 `nullptr` 会吞掉错误**——失败时只返回 `false`，且**不产生任何诊断**
 * （不构造错误对象、不格式化系统错误文本；连 errno 都可能已被覆盖）。
 * 只在「确实不关心失败」的 best-effort 场景使用（清理临时文件、关闭时
 * flush）；**不要**在请求处理路径里用它。
 *
 * @note 实现见 `src/platform/atomic_file.cpp`：严格/宽松共用同一份平台逻辑
 *       （旧 `int* error` 核心），`err == nullptr` 时跳过错误构造，不复制分支。
 * @warning 本接口是 `docs/modules/loose-api.md` 的示范：新增底层接口照此格式
 *          提供 `= nullptr` 默认参数，并登记到《Loose API 清单》。
 */
// TODO(loose-api): 本接口属宽松 API，纳入《Loose API 清单》。
bool AtomicRename(const std::string& from, const std::string& to,
                  error::ErrorPtr* err = nullptr);

/**
 * @brief 显式传 `nullptr` 的宽松入口；与省略 `err` 完全等价。
 *
 * @param from [in] 同 `AtomicRename`。借用。
 * @param to   [in] 同 `AtomicRename`。借用。
 * @return 成功 `true`；失败 `false`（**不产生诊断**）。
 *
 * @note 存在的唯一原因：`AtomicRename(from, to, nullptr)` 同时匹配
 *       `ErrorPtr*` 与旧 `int*`，会产生重载歧义；`std::nullptr_t` 是精确匹配，
 *       用它把「显式忽略」固定到宽松语义上。实现直接转调 `ErrorPtr*` 入口。
 */
inline bool AtomicRename(const std::string& from, const std::string& to,
                         std::nullptr_t) {
    return AtomicRename(from, to, static_cast<error::ErrorPtr*>(nullptr));
}

/**
 * @brief 旧 errno 形态（**保留**，已有调用方）：原子改名，失败写平台错误码。
 *
 * @param from  [in] 源路径（UTF-8）；必须存在。借用。
 * @param to    [in] 目标路径（UTF-8）；可已存在（会被覆盖）。借用。
 * @param error [out] 失败时写 errno 风格错误码（Linux `errno` /
 *              Windows `GetLastError`）；成功时保持原值。可传 `nullptr`
 *              表示不写错误码。**默认值已移除**：2 参调用现在由 `ErrorPtr`
 *              宽松入口承接（行为等价），本形态供需要平台裸码的调用方显式使用。
 * @return `true`=成功；`false`=失败（`error` 已写，若非空）。
 *
 * @note 新代码请用 `ErrorPtr` 形态：它把平台错误码映射成公共 `ErrorCode`，
 *       便于程序化处理（本形态只为兼容保留）。
 */
bool AtomicRename(const std::string& from, const std::string& to, int* error);

/**
 * @brief 删除文件；不存在视为成功（幂等）。
 *
 * @param path [in] 路径（UTF-8）。借用，函数返回后不再引用。
 * @param err  [out] 失败原因出口；**可为 `nullptr`（宽松用法）**。
 *             严格用法传 `&err`：失败时写入非空 `ErrorPtr`（`Code()` 已映射），
 *             成功（含「本来就不存在」）时置空。
 *             宽松用法传 `nullptr`：失败时**不构造错误对象**，只返回 `false`。
 * @return
 * - `true`：已删除**或本来不存在**（幂等）——调用方不用再判 ENOENT；
 * - `false`：删除失败（如 Windows 上文件仍被打开）——严格用法下 `err` 非空，
 *   调用方需重试或延后。
 *
 * @note **本函数不删目录**：路径是目录（含空目录）时两平台都返回 `false`
 *       （POSIX `unlink(2)` → `EISDIR`；Windows `DeleteFileW` → 探测后
 *       `ERROR_DIRECTORY`，均映射 `kInvalidArgument`）。不要把它当 `rm -r`
 *       或 `RemoveDirectory` 用：空目录在 Linux 上曾经会被 `remove(3)`
 *       静默删掉，这是已修掉的 P1 跨平台差异。
 *
 * ## ⚠️ Loose API
 * **传 `nullptr` 会吞掉错误**——失败时只返回 `false`，且**不产生任何诊断**
 * （不构造错误对象、不格式化系统错误文本；连 errno 都可能已被覆盖）。
 * 只用于 best-effort 清理；**不要**在请求处理路径里用它。
 *
 * @note 实现见 `src/platform/atomic_file.cpp`；严格/宽松共用旧 `int* error` 核心。
 * @warning Windows 上**打开中的文件删不掉**（`ERROR_SHARING_VIOLATION`）——
 *          调用方需重试或延后，宽松用法会把这个失败静默掉。
 */
// TODO(loose-api): 本接口属宽松 API，纳入《Loose API 清单》。
bool DeleteFileIfExists(const std::string& path, error::ErrorPtr* err = nullptr);

/**
 * @brief 显式传 `nullptr` 的宽松入口；与省略 `err` 完全等价。
 * @param path [in] 同 `DeleteFileIfExists`。借用。
 * @return 成功（含本来不存在）`true`；失败 `false`（**不产生诊断**）。
 * @note 只为消除 `nullptr` 在 `ErrorPtr*` / 旧 `int*` 之间的重载歧义。
 */
inline bool DeleteFileIfExists(const std::string& path, std::nullptr_t) {
    return DeleteFileIfExists(path, static_cast<error::ErrorPtr*>(nullptr));
}

/**
 * @brief 旧 errno 形态（**保留**）：删除文件，不存在视为成功。
 *
 * @param path  [in] 路径（UTF-8）。借用。
 * @param error [out] 失败时写错误码（不存在也算成功，不写）。可传 `nullptr`。
 *              **默认值已移除**：2 参调用现在由 `ErrorPtr` 宽松入口承接。
 * @return `true`=已删除或本来不存在；`false`=删除失败。
 *
 * @note 新代码请用 `ErrorPtr` 形态（可拿到公共 `ErrorCode`）。
 */
bool DeleteFileIfExists(const std::string& path, int* error);

}  // namespace go2cpp::platform
