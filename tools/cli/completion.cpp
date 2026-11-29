/**
 * @file completion.cpp
 * @brief `completion bash|zsh`：从注册表生成补全脚本。
 *
 * @details 只补「第一层子命令名」与全局 `--help`，不猜选项、不做动态补全：
 *          CLI 是无状态进程，运行期无法知道某个子命令当前需要什么参数。
 *          命令名全部来自 `Commands()`，因此新增命令自动出现在补全里。
 *
 * ## 边界与陷阱
 *
 * - 输出到 stdout，退出码 0；未知 shell 是用法错误（`kUsage`），不静默降级；
 * - 生成文本里的命令名只含 `[a-z]`，无需 shell 转义；若将来允许其它字符，
 *   必须同步加引号，否则补全脚本可被注入。
 */

#include "registry.hpp"

#include "cli.hpp"

#include <cstdio>
#include <string>

namespace go2cpp::cli {
namespace {

void PrintText(const char* text) { std::fputs(text, stdout); }

void PrintName(std::string_view name) {
    std::printf("%.*s", static_cast<int>(name.size()), name.data());
}

}  // namespace

void PrintCompletionHelp() {
    PrintText(
        "用法: go2cpp-cli completion <bash|zsh>\n"
        "\n"
        "生成 shell 补全脚本；命令列表由子命令注册表生成，新增命令自动出现。\n"
        "\n"
        "示例:\n"
        "  go2cpp-cli completion bash > /etc/bash_completion.d/go2cpp-cli\n"
        "  go2cpp-cli completion zsh  > ~/.zsh/completions/_go2cpp-cli\n");
}

int RunCompletion(const std::vector<std::string>& args) {
    if (args.empty() || args.front() == "-h" || args.front() == "--help") {
        PrintCompletionHelp();
        return 0;
    }
    if (args.size() != 1) {
        throw CliError(ExitCode::kUsage,
                       "completion 只接受 1 个参数（bash 或 zsh），实际 " +
                           std::to_string(args.size()) + " 个");
    }

    const std::string& shell = args.front();
    if (shell == "bash") {
        PrintText(
            "# bash completion for go2cpp-cli（由 go2cpp-cli completion bash 生成）\n"
            "_go2cpp_cli() {\n"
            "  local cur\n"
            "  cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
            "  if [ \"$COMP_CWORD\" -eq 1 ]; then\n"
            "    COMPREPLY=( $(compgen -W \"");
        for (const CommandSpec& spec : Commands()) {
            PrintName(spec.name);
            PrintText(" ");
        }
        PrintText(
            "--help --version\" -- \"$cur\") )\n"
            "    return 0\n"
            "  fi\n"
            "  if [ \"$COMP_CWORD\" -eq 2 ]; then\n"
            "    COMPREPLY=( $(compgen -W \"--help\" -- \"$cur\") )\n"
            "  fi\n"
            "}\n"
            "complete -F _go2cpp_cli go2cpp-cli\n");
        return 0;
    }
    if (shell == "zsh") {
        PrintText(
            "#compdef go2cpp-cli\n"
            "# 由 go2cpp-cli completion zsh 生成\n"
            "_go2cpp_cli() {\n"
            "  local -a commands\n"
            "  commands=(\n");
        for (const CommandSpec& spec : Commands()) {
            PrintText("    '");
            PrintName(spec.name);
            PrintText(":");
            std::printf("%s", spec.summary.data());
            PrintText("'\n");
        }
        PrintText(
            "  )\n"
            "  _describe 'command' commands\n"
            "}\n"
            "compdef _go2cpp_cli go2cpp-cli\n");
        return 0;
    }
    throw CliError(ExitCode::kUsage,
                   "不支持的 shell '" + shell + "'；可选 bash 或 zsh");
}

}  // namespace go2cpp::cli
