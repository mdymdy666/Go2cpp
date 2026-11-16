#pragma once

/**
 * @file debug_cli.hpp
 * @brief `dump scheduler` 的命令行解析与输出（P1）。
 *
 * **形态说明（重要，不要误解）**：
 *   本文件提供的是**进程内** CLI —— 调用方把自己的 `Scheduler&` 交给它，
 *   它负责解析参数、采集快照、序列化并写出。
 *   真正的「跨进程 dump 另一个正在运行的进程」需要**信号或注入机制**
 *   （例如注册 SIGUSR1 处理函数把 dump 写到文件），那属于后续阶段，
 *   **本文件不声称具备该能力**。
 *
 * 命令行形状（对齐使用者给定的形式）：
 *     Go2Cpp dump scheduler [--options] ... [scheduler_name]
 *   其中 `scheduler_name` 当前**仅作标识显示**：项目没有"调度器名字"这一概念
 *   （`SchedulerConfig` 无 name 字段），因此名称由调用方通过 `DumpOptions::name`
 *   传入，缺省为 `main`。这一点在设计文档里也标注过。
 *
 * ## 模块定位
 *
 * `debug` 的命令行层：解析 `dump scheduler|events` 参数，调用
 * `DebugScheduler`/`DebugEventCollector` 序列化，并写到 stdout 或文件。
 * 它是**进程内** CLI，不提供跨进程 dump 能力。
 *
 * ## 本文件定义什么
 *
 * - `DumpTarget` / `DumpCommand`：目标与解析结果；
 * - `ParseDumpCommand`：纯函数参数解析；
 * - `DefaultDumpFileName` / `WriteDumpFile`：默认文件名与原子写文件；
 * - `RunEventsDump` / `RunDump` / `RunDumpCli`：执行入口。
 *
 * ## 阅读建议
 *
 * 先看 `ParseDumpCommand` 的 5 个步骤，再看 `WriteDumpFile` 的临时文件 +
 * rename 原子替换，最后看 `RunDumpCli` 如何把 argc/argv 转成参数列表。
 *
 * ## 边界与陷阱
 *
 * `--follow-timeout` 默认 1000ms，避免空进程永不退出；`append=true` 时
 * 退化为直接追加、不保证原子；未知目标/选项一律解析失败，不会静默降级。
 * `dump events --follow` 支持 `--output`（写指定文件，缺省 stdout）；
 * `dump scheduler` 不支持 `--follow`，返回明确错误而不是静默产出一次性快照；
 * 没有 `DebugEventCollector` 的 `RunDumpCli` 对 `dump events` 明确报错。
 */

#include "go2cpp/debug/debug_events.hpp"
#include "go2cpp/debug/debug_scheduler.hpp"

#include <cstdio>
#include <string>

#if defined(_WIN32)
#include <windows.h>  // MoveFileExA：Windows 的 rename 不能覆盖已有文件
#endif
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace go2cpp::debug {

/**
 * @brief dump 的目标对象。
 *
 * ## 定位
 * `DumpCommand::target` 的取值，决定 `RunDump` 分派到 scheduler 还是 events。
 */
enum class DumpTarget {
    kScheduler,  ///< dump scheduler（默认，保持向后兼容）。
    kEvents,     ///< dump events（需要调用方提供 DebugEventCollector）。
};

/**
 * @brief 解析后的 dump 命令。
 *
 * ## 定位
 * `ParseDumpCommand` 的输出、`RunDump`/`RunEventsDump` 的输入；纯数据。
 *
 * ## 不变量
 * - `valid == true` 时 `error` 为空；失败时 `error` 说明原因；
 * - `follow == true` 时 `follow_batches == 0` 表示不限批数；
 * - `output` 为空或 `"-"` 表示 stdout。
 */
struct DumpCommand {
    bool valid{false};
    DumpTarget target{DumpTarget::kScheduler};
    DumpFormat format{DumpFormat::kText};
    std::string output;      ///< 空或 "-" 表示 stdout。
    bool append{false};      ///< 追加而非覆盖（仅对文件输出有效）。
    std::string name{"main"};///< scheduler_name（仅作标识）。
    DumpOptions options;
    /// --follow[=N]：是否持续跟随输出。
    bool follow{false};
    /// 跟随上限批数；仅当 follow 为真时有意义，0 表示不限制。
    std::size_t follow_batches{0};
    /// 跟随轮询间隔（--follow-interval=ms）。
    std::chrono::milliseconds follow_interval{10};
    /// 跟随总超时（--follow-timeout=ms）；默认 1000ms，避免空进程永不退出。
    std::chrono::milliseconds follow_timeout{1000};
    std::string error;       ///< 解析失败原因（valid=false 时有效）。
};

/// 解析形如 ["dump","scheduler","--format=json","--output=f"] 的参数列表。
/// @note 只解析，不产生任何副作用；失败时 `valid=false` 且 `error` 说明原因。
/**
 * @brief 解析 `dump ...` 参数列表。
 *
 * ## 步骤
 * step1. 消费可选的 `dump` 前缀与目标名；非法目标立即报错，不静默降级；
 * step2. 逐项解析格式/输出/追加/段裁剪等选项；
 * step3. 解析 follow 的数值参数并做范围校验；
 * step4. 未知选项报错；不带 `-` 的位置参数作为 scheduler_name；
 * step5. 全部通过后置 `valid=true`。
 */
inline DumpCommand ParseDumpCommand(const std::vector<std::string>& args) {
    // step1: 目标名
    DumpCommand command;
    std::size_t index = 0;
    if (index < args.size() && args[index] == "dump") {
        ++index;
    }
    if (index < args.size() && args[index] == "scheduler") {
        command.target = DumpTarget::kScheduler;
        ++index;
    } else if (index < args.size() && args[index] == "events") {
        command.target = DumpTarget::kEvents;
        ++index;
    } else if (index < args.size() && !args[index].empty() && args[index][0] != '-') {
        // 位置参数出现在这里说明它是目标名而不是 scheduler_name。
        // 此时若它不是合法目标，必须报错，**不能**静默当成 scheduler。
        command.error = "unknown target: " + args[index];
        return command;
    }
    // step2/step3: 逐项解析选项与数值参数
    for (; index < args.size(); ++index) {
        const std::string& arg = args[index];
        if (arg == "--format=text") {
            command.format = DumpFormat::kText;
        } else if (arg == "--format=ini") {
            command.format = DumpFormat::kIni;
        } else if (arg == "--format=json") {
            command.format = DumpFormat::kJson;
        } else if (arg.rfind("--format=", 0) == 0) {
            command.error = "unknown format: " + arg.substr(9);
            return command;
        } else if (arg.rfind("--output=", 0) == 0) {
            command.output = arg.substr(9);
        } else if (arg == "-o" && index + 1 < args.size()) {
            command.output = args[++index];
        } else if (arg == "--follow") {
            command.follow = true;
            command.follow_batches = 0;   // 0 = 不限制
        } else if (arg.rfind("--follow=", 0) == 0) {
            const std::string value = arg.substr(9);
            long parsed = 0;
            try {
                parsed = std::stol(value);
            } catch (...) {
                command.error = "--follow 的值不是整数: " + value;
                return command;
            }
            if (parsed <= 0) {
                command.error = "--follow=N 需要正整数";
                return command;
            }
            command.follow = true;
            command.follow_batches = static_cast<std::size_t>(parsed);
        } else if (arg.rfind("--follow-interval=", 0) == 0) {
            const std::string value = arg.substr(18);
            long parsed = 0;
            try {
                parsed = std::stol(value);
            } catch (...) {
                command.error = "--follow-interval 的值不是整数: " + value;
                return command;
            }
            if (parsed < 0) {
                command.error = "--follow-interval 不能为负";
                return command;
            }
            command.follow_interval = std::chrono::milliseconds(parsed);
        } else if (arg.rfind("--follow-timeout=", 0) == 0) {
            const std::string value = arg.substr(17);
            long parsed = 0;
            try {
                parsed = std::stol(value);
            } catch (...) {
                command.error = "--follow-timeout 的值不是整数: " + value;
                return command;
            }
            if (parsed < 0) {
                command.error = "--follow-timeout 不能为负";
                return command;
            }
            command.follow_timeout = std::chrono::milliseconds(parsed);
        } else if (arg == "--append") {
            command.append = true;
        } else if (arg == "--truncate") {
            command.append = false;
        } else if (arg == "--summary") {
            command.options.include_processors = false;
            command.options.include_machines = false;
        } else if (arg == "--processors") {
            command.options.include_processors = true;
            command.options.include_machines = false;
            command.options.include_metrics = false;
        } else if (arg == "--machines") {
            command.options.include_processors = false;
            command.options.include_machines = true;
            command.options.include_metrics = false;
        } else if (arg == "--metrics") {
            command.options.include_processors = false;
            command.options.include_machines = false;
            command.options.include_metrics = true;
        } else if (arg == "--no-processors") {
            command.options.include_processors = false;
        } else if (arg == "--no-machines") {
            command.options.include_machines = false;
        } else if (arg == "--no-metrics") {
            command.options.include_metrics = false;
        } else if (arg == "--help" || arg == "-h") {
            command.error = "usage: dump {scheduler|events} [--format=text|ini|json] "
                            "[--output=<file>|-] [--append|--truncate] "
                            "[--summary|--processors|--machines|--metrics] "
                            "[--no-processors] [--no-machines] [--no-metrics] [--follow[=N]] [--follow-interval=ms] [name]";
            return command;
        } else if (!arg.empty() && arg[0] == '-') {
            command.error = "unknown option: " + arg;
            return command;
        } else {
            command.name = arg;  // 位置参数：scheduler_name
        }
    }
    // step5: 全部参数合法
    command.valid = true;
    return command;
}

/// 生成默认文件名：含 pid 与墙上时间，避免多进程互相覆盖。
inline std::string DefaultDumpFileName() {
    char buffer[128];
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                             now.time_since_epoch()).count();
#if defined(__unix__) || defined(__APPLE__)
    const long pid = static_cast<long>(::getpid());
#else
    const long pid = 0;
#endif
    std::snprintf(buffer, sizeof(buffer), "go2cpp-dump-%ld-%lld.txt", pid,
                  static_cast<long long>(seconds));
    return std::string(buffer);
}

/**
 * @brief 原子写入文本文件（临时文件 + rename）。
 *
 * 依赖：POSIX rename 的原子性（同目录内）。
 * 对上层提供：要么完整写入，要么不产生目标文件 —— 避免"半截 dump"。
 * @note `append=true` 时退化为**直接追加**（不保证原子），因为追加本身无法原子完成；
 *       这一点在文档中明确说明，不隐瞒。
 * @return 成功返回 true；失败时 `error` 填原因。
 *
 * ## 步骤
 * step1. `append=true`：直接以 `"ab"` 追加，短写报错；
 * step2. 覆盖模式：先写 `path + ".tmp"`；
 * step3. 短写则删除临时文件并报错，避免留下半截 dump；
 * step4. `rename` 原子替换目标；失败同样删除临时文件。
 */
inline bool WriteDumpFile(const std::string& path, const std::string& text,
                          bool append, std::string* error) {
    // step1: 追加模式无法原子，退化为直接写
    if (append) {
        std::FILE* file = std::fopen(path.c_str(), "ab");
        if (file == nullptr) {
            if (error) *error = "cannot open for append: " + path;
            return false;
        }
        const std::size_t written = std::fwrite(text.data(), 1, text.size(), file);
        std::fclose(file);
        if (written != text.size()) {
            if (error) *error = "short write: " + path;
            return false;
        }
        return true;
    }
    // step2: 覆盖模式先写临时文件
    const std::string temporary = path + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr) {
        if (error) *error = "cannot open temp file: " + temporary;
        return false;
    }
    const std::size_t written = std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
    // step3: 短写则清理临时文件
    if (written != text.size()) {
        std::remove(temporary.c_str());
        if (error) *error = "short write: " + temporary;
        return false;
    }
    // step4: 原子替换。POSIX rename 会覆盖目标；Windows 的 rename 目标已存在时
    // 必失败（RunDump 二次写返回 false，P2-09），所以 Windows 用 MoveFileExA
    // 的 MOVEFILE_REPLACE_EXISTING + WRITE_THROUGH（同目录内仍是重命名语义）。
    bool replaced = false;
#if defined(_WIN32)
    replaced = ::MoveFileExA(temporary.c_str(), path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    replaced = std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    if (!replaced) {
        std::remove(temporary.c_str());
        if (error) *error = "rename failed: " + path;
        return false;
    }
    return true;
}

/// 执行一次 events dump：序列化事件缓冲并写到 stdout 或文件。
/// @note 使用只读快照（Peek），**不会消耗**采集器里的事件。
/**
 * @brief 执行一次 events dump。
 *
 * ## 步骤
 * step1. 校验命令；
 * step2. 按格式序列化只读快照（`Peek` 不消耗事件）；
 * step3. `--follow` 时逐批输出每事件一行 JSON（`--output` 指定文件，缺省 stdout）；
 * step4. 否则写 stdout 或文件。
 */
inline bool RunEventsDump(const DumpCommand& command, DebugEventCollector& collector,
                          std::string* text_out, std::string* error) {
    // step1: 命令必须已通过解析
    if (!command.valid) {
        if (error) *error = command.error.empty() ? "invalid command" : command.error;
        return false;
    }
    std::string text;
    switch (command.format) {
        case DumpFormat::kIni:
            text = collector.DumpIni(command.options.event_limit);
            break;
        case DumpFormat::kJson:
            text = collector.DumpJson(command.options.event_limit);
            break;
        case DumpFormat::kText:
            text = collector.DumpText(command.options.event_limit);
            break;
    }
    // step3: --follow 逐批写出（每事件一行 JSON）；--output 指定文件时写文件，
    // 否则写 stdout。不能忽略 output，否则 `--follow --output=f` 会假装成功。
    if (command.follow) {
        const bool to_stdout = command.output.empty() || command.output == "-";
        std::FILE* output_file = nullptr;
        if (!to_stdout) {
            output_file = std::fopen(command.output.c_str(), command.append ? "ab" : "wb");
            if (output_file == nullptr) {
                if (error) *error = "cannot open follow output: " + command.output;
                return false;
            }
        }
        bool write_failed = false;
        const std::size_t batches = FollowEvents(
            collector,
            [to_stdout, output_file, &write_failed](const std::vector<SchedulerEvent>& events) {
                std::FILE* target = to_stdout ? stdout : output_file;
                for (const auto& event : events) {
                    std::string line = "{\"type\": \"";
                    line += EventTypeName(event.type);
                    line += "\", \"task_id\": ";
                    line += std::to_string(event.task_id);
                    line += ", \"machine_id\": ";
                    line += std::to_string(event.machine_id);
                    line += ", \"processor_id\": ";
                    line += std::to_string(event.processor_id);
                    line += ", \"task_state\": ";
                    line += std::to_string(static_cast<int>(event.task_state));
                    line += ", \"steady_ns\": ";
                    line += std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               event.timestamp.time_since_epoch()).count());
                    line += "}\n";
                    if (std::fwrite(line.data(), 1, line.size(), target) != line.size()) {
                        write_failed = true;
                        return false;   // 让 FollowEvents 立即停止
                    }
                }
                (void)std::fflush(target);
                return true;
            },
            command.follow_interval, command.follow_batches, command.follow_timeout);
        if (output_file != nullptr) {
            (void)std::fclose(output_file);
        }
        if (write_failed) {
            if (error) {
                *error = "short write to " + (to_stdout ? std::string("stdout") : command.output);
            }
            return false;
        }
        if (text_out != nullptr) {
            *text_out = "(followed " + std::to_string(batches) + " batches)";
        }
        return true;
    }
    if (text_out != nullptr) {
        *text_out = text;
    }
    // step4: 输出到 stdout 或文件
    if (command.output.empty() || command.output == "-") {
        const std::size_t written = std::fwrite(text.data(), 1, text.size(), stdout);
        if (written != text.size()) {
            if (error) *error = "short write to stdout";
            return false;
        }
        return true;
    }
    return WriteDumpFile(command.output, text, command.append, error);
}

/// 执行一次 dump：序列化并写到 stdout 或文件。
/// @return 成功返回 true；失败时 `error` 填原因。
inline bool RunDump(const DumpCommand& command, Scheduler& scheduler,
                    std::string* text_out, std::string* error) {
    if (!command.valid) {
        if (error) *error = command.error.empty() ? "invalid command" : command.error;
        return false;
    }
    // dump scheduler 只做一次性快照，没有事件流可跟随；必须明确拒绝，
    // 不能静默忽略 --follow 然后当成普通 dump 返回成功。
    if (command.follow) {
        if (error) *error = "dump scheduler does not support --follow (only dump events does)";
        return false;
    }
    DebugScheduler proxy(scheduler);
    const std::string text = proxy.Dump(command.format, command.options);
    if (text_out != nullptr) {
        *text_out = text;
    }
    if (command.output.empty() || command.output == "-") {
        const std::size_t written = std::fwrite(text.data(), 1, text.size(), stdout);
        if (written != text.size()) {
            if (error) *error = "short write to stdout";
            return false;
        }
        return true;
    }
    return WriteDumpFile(command.output, text, command.append, error);
}

/// 统一入口：按 command.target 分派到 scheduler 或 events。
inline bool RunDump(const DumpCommand& command, Scheduler& scheduler,
                    DebugEventCollector& collector, std::string* text_out,
                    std::string* error) {
    if (command.target == DumpTarget::kEvents) {
        return RunEventsDump(command, collector, text_out, error);
    }
    return RunDump(command, scheduler, text_out, error);
}

/// 内部辅助：把 argc/argv 转成参数列表并解析；失败时返回 false 并填 `error`。
/// @note 供 `RunDumpCli` 的两个重载复用；`argv[i] == nullptr` 视为参数错误。
inline bool ParseDumpCliArgs(int argc, const char* const* argv, DumpCommand* command,
                             std::string* error) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        // 防御：调用方把 argc 写得比实际数组长时，argv[i] 可能越界读到 nullptr，
        // 直接 emplace_back 会抛 basic_string: construction from null 并终止进程。
        // 这里遇到 nullptr 就停止解析，返回参数错误而不是崩溃。
        if (argv == nullptr || argv[i] == nullptr) {
            if (error) *error = "null argument in argv";
            return false;
        }
        args.emplace_back(argv[i]);
    }
    *command = ParseDumpCommand(args);
    if (!command->valid) {
        if (error) *error = command->error;
        return false;
    }
    return true;
}

/// 便捷入口：直接吃 argc/argv（只支持 `dump scheduler`）。
/// @return 0 表示成功；1 表示参数错误或能力缺失；2 表示写出/语义失败。
/// @note `dump events` 需要 `DebugEventCollector`；本重载没有采集器，因此
///       **明确报错**（返回 1），绝不静默降级成 scheduler dump。要 dump events
///       请用带 collector 的重载。
inline int RunDumpCli(int argc, const char* const* argv, Scheduler& scheduler,
                      std::string* error) {
    DumpCommand command;
    if (!ParseDumpCliArgs(argc, argv, &command, error)) {
        return 1;
    }
    if (command.target == DumpTarget::kEvents) {
        if (error) {
            *error = "dump events needs a DebugEventCollector; use the RunDumpCli "
                     "overload that takes one";
        }
        return 1;
    }
    std::string local_error;
    if (!RunDump(command, scheduler, nullptr, &local_error)) {
        if (error) *error = local_error;
        return 2;
    }
    return 0;
}

/// 便捷入口：直接吃 argc/argv，支持 `dump scheduler` 与 `dump events`。
/// @return 0 表示成功；1 表示参数错误；2 表示写出/语义失败。
inline int RunDumpCli(int argc, const char* const* argv, Scheduler& scheduler,
                      DebugEventCollector& collector, std::string* error) {
    DumpCommand command;
    if (!ParseDumpCliArgs(argc, argv, &command, error)) {
        return 1;
    }
    std::string local_error;
    if (!RunDump(command, scheduler, collector, nullptr, &local_error)) {
        if (error) *error = local_error;
        return 2;
    }
    return 0;
}

}  // namespace go2cpp::debug
