/**
 * @file main.cpp
 * @brief go2cpp-cli 入口：命令分发 + 统一错误出口。
 *
 * @details 这里只做三件事：
 *   1. 把 `argc/argv` 转成 `std::vector<std::string>`（后续逻辑不再碰 C 字符串）；
 *   2. 处理全局开关（`--help`/`--version`/`help <command>`）并分发子命令；
 *   3. 捕获 `CliError` 并按约定退出码退出，其它异常统一按 1 处理。
 *
 * ## 为什么在这里忽略 SIGPIPE
 *
 * CLI 会往 socket 与 stdout 写数据。对端提前关闭时，默认的 SIGPIPE 会直接杀掉
 * 进程（退出码 141），使用者只会看到「命令莫名死了」。忽略后，`write` 返回 EPIPE，
 * 由 `transport.cpp` 转成带上下文的错误文案。
 *
 * ## 边界与陷阱
 *
 * - 不打印栈回溯、不写日志文件：这是命令行工具，错误只走 stderr，便于管道处理。
 * - 未知命令不给「最接近的猜测」：静默纠错会让脚本把拼写错误当成成功。
 */

#include "cli.hpp"
#include "registry.hpp"
#include "help.hpp"

#include <csignal>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

using go2cpp::cli::CliError;
using go2cpp::cli::ExitCode;

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);

    std::vector<std::string> arguments;
    if (argc > 1) {
        arguments.reserve(static_cast<std::size_t>(argc - 1));
        for (int index = 1; index < argc; ++index) {
            arguments.emplace_back(argv[index]);
        }
    }

    try {
        if (arguments.empty()) {
            go2cpp::cli::PrintMainHelp();
            return 0;
        }

        const std::string command = arguments.front();
        const std::vector<std::string> rest(arguments.begin() + 1, arguments.end());

        if (command == "-h" || command == "--help" || command == "help") {
            if (rest.empty()) {
                go2cpp::cli::PrintMainHelp();
                return 0;
            }
            const auto* spec = go2cpp::cli::FindCommand(rest.front());
            if (spec == nullptr) {
                throw CliError(ExitCode::kUsage, "未知命令 '" + rest.front() +
                                                     "'；运行 `go2cpp-cli --help` 查看可用命令");
            }
            spec->print_help();
            return 0;
        }
        if (command == "-v" || command == "--version") {
            go2cpp::cli::PrintVersion();
            return 0;
        }

        // 分发只查注册表；新增命令不需要改这里。
        if (const auto* spec = go2cpp::cli::FindCommand(command); spec != nullptr) {
            return spec->run(rest);
        }

        throw CliError(ExitCode::kUsage,
                       "未知命令 '" + command + "'；运行 `go2cpp-cli --help` 查看可用命令");
    } catch (const CliError& error) {
        std::fprintf(stderr, "go2cpp-cli: %s\n", error.what());
        return static_cast<int>(error.code());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "go2cpp-cli: 内部错误：%s\n", error.what());
        return static_cast<int>(ExitCode::kFailure);
    }
}
