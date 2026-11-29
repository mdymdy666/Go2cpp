#pragma once

/**
 * @file registry.hpp
 * @brief 子命令注册表：名字、摘要、执行体、帮助函数集中在一张表里。
 *
 * @details 之前 `main.cpp` 的分发、`help <command>`、主帮助命令列表、补全脚本
 *          各自手写一份命令名，新增一个命令要改 4 处，且容易漏改（例如补全里
 *          出现已删除的命令）。这里把「命令」建模为数据：
 *
 *          - `Commands()` 是**唯一事实源**，按显示顺序返回；
 *          - `FindCommand(name)` 供分发与 `help <command>` 使用；
 *          - 主帮助的命令列表、bash/zsh 补全都遍历该表生成。
 *
 *          新增一个命令 = 在 `registry.cpp` 的表里加 1 项 + 写执行体/帮助函数；
 *          分发、主帮助、补全 **0 处改动**。
 *
 * ## 边界与陷阱
 *
 * - 表项里的 `name` / `summary` 必须是静态存储期字符串（`string_view` 不拥有）；
 * - 执行体与帮助函数不得为 null；表在首次调用时构造，之后只读，可安全并发读；
 * - 命令名区分大小写，不支持前缀匹配与别名（脚本不应把拼写错误当成功）。
 */

#include <string>
#include <string_view>
#include <vector>

namespace go2cpp::cli {

/// 一个子命令的注册项。
struct CommandSpec {
    std::string_view name;                             ///< 命令名（不含 `go2cpp-cli ` 前缀）。
    std::string_view summary;                          ///< 主帮助里的一行摘要。
    int (*run)(const std::vector<std::string>& args);  ///< 执行体；参数不含命令名。
    void (*print_help)();                              ///< 打印该命令的 `--help`。
};

/// 全部已注册命令（按主帮助显示顺序）。
const std::vector<CommandSpec>& Commands();

/// 按名查找命令；未注册返回 nullptr。
const CommandSpec* FindCommand(std::string_view name);

/// 打印主帮助的「命令:」段（由注册表生成，列宽 10）。
void PrintCommandList();

/// `completion <shell>` 的执行体：生成 bash / zsh 补全脚本。
int RunCompletion(const std::vector<std::string>& args);

/// `completion --help`。
void PrintCompletionHelp();

}  // namespace go2cpp::cli
