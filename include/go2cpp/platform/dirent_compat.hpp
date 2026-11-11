/**
 * @file dirent_compat.hpp
 * @brief POSIX `<dirent.h>` 目录遍历的跨平台替代：`std::filesystem` 实现。
 *
 * ## 为什么存在
 * `src/bento/app/capability.cpp`、`src/bento/app/file_browser.cpp` 等用
 * `opendir`/`readdir`/`closedir` 枚举目录。MSVC 的 CRT 没有 `<dirent.h>`
 * （MinGW-w64 有），Windows 侧直接包含会 `fatal error C1083`。
 * `std::filesystem` 是 C++17 标准接口，MSVC 与 libstdc++ 都提供，语义与
 * `readdir` 等价，因此统一收敛到本头，业务文件不再直接碰 `DIR*`。
 *
 * ## 与 POSIX `readdir` 的差异（调用方必须知道）
 * 1. **不返回 `.` 与 `..`**：`std::filesystem::directory_iterator` 明确排除，
 *    而 `readdir` 会返回；原来靠跳过 `.`/`..` 的代码可以删掉该判断；
 * 2. **顺序不保证**：与 `readdir` 相同（文件系统顺序），需要有序结果请自行排序；
 * 3. **错误用 `std::error_code` 返回**，不设 `errno`：Windows 与 POSIX 的错误码
 *    来源不同（`WSAGetLastError` vs `errno`），统一用 error_code 才可移植；
 * 4. **符号链接**：`directory_entry` 不跟随符号链接做遍历（与 `readdir` 一致）；
 *    需要判断目标类型时用 `entry.is_regular_file(ec)` 等显式查询。
 *
 * ## 用法
 * ```cpp
 * std::error_code ec = go2cpp::platform::ForEachDirEntry(dir, [&](const auto& entry) {
 *     const std::string name = entry.path().filename().string();
 *     return true;  // 返回 false 提前结束
 * });
 * if (ec) { ... }   // 目录不存在/无权限
 * ```
 */
#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

namespace go2cpp::platform {

namespace detail {

/// @brief 调用目录回调：支持 `bool` 与 `void` 两种返回类型。
/// @return true = 继续遍历；false = 调用方要求提前结束。
template <typename Callback>
inline bool InvokeDirEntry(Callback& callback, const std::filesystem::directory_entry& entry) {
    using Result = std::invoke_result_t<Callback&, const std::filesystem::directory_entry&>;
    if constexpr (std::is_void_v<Result>) {
        callback(entry);
        return true;
    } else {
        return static_cast<bool>(callback(entry));
    }
}

}  // namespace detail

/**
 * @brief 遍历目录项（只读、不递归、不排序）。
 *
 * @param path [in] 目录路径；不可为空。相对路径按进程当前目录解析。
 * @param callback [in] 目录项回调，签名
 *        `bool(const std::filesystem::directory_entry&)` 或
 *        `void(const std::filesystem::directory_entry&)`；返回 false 时提前结束。
 *        回调在遍历期间同步调用，不得在回调里删除/重命名**当前正在遍历的目录本身**
 *        （删除子项是允许的，但可能影响后续枚举结果，与 POSIX 行为一致）。
 *
 * @return 空 `std::error_code` = 成功遍历完成；非空 = 打开/迭代目录失败
 *         （`std::errc::no_such_file_or_directory` / `permission_denied` 等）。
 *         调用方**必须**检查返回值：空目录返回空 error_code，不是错误。
 *
 * ## 定位
 * 这是本项目**唯一**的目录枚举入口：业务代码不再直接包含 `<dirent.h>`，也不
 * 自己写 `_findfirst`/`FindFirstFile`。绕过它会重新引入平台分支散落的问题。
 *
 * ## 并发/失败语义
 * - 调用约束：遍历期间目录被其它线程修改的行为与 `readdir` 相同（未定义但不会
 *   崩溃，`directory_iterator` 的 `increment(ec)` 会报错）；
 * - 原子性：无——逐项回调，中途失败时已回调的项不会回滚；
 * - 失败语义：`noexcept` 之外只传播回调自身抛出的异常；`directory_iterator`
 *   的构造/递增错误全部转成 error_code，不抛。
 */
template <typename Callback>
inline std::error_code ForEachDirEntry(const std::string& path, Callback&& callback) {
    std::error_code ec;
    std::filesystem::directory_iterator iterator(path, ec);
    if (ec) {
        return ec;
    }
    // 必须用 increment(ec) 显式推进：range-for 调用的是无 error_code 的
    // operator++，遍历中途目录被删/权限变化会抛 filesystem_error，而本函数的
    // 契约是「构造/递增错误全部转成 error_code，不抛」（见上方失败语义）。
    const std::filesystem::directory_iterator end;
    while (iterator != end) {
        if (!detail::InvokeDirEntry(callback, *iterator)) {
            break;
        }
        iterator.increment(ec);
        if (ec) {
            return ec;
        }
    }
    return std::error_code{};
}

}  // namespace go2cpp::platform
