/**
 * @file registry.cpp
 * @brief 子命令注册表实现：一张静态表 + 线性查找。
 *
 * @details 命令数量 <20，线性查找比哈希表更简单且对缓存友好；表只在首次使用时
 *          构造一次，之后只读，多个线程同时查表安全。
 */

#include "registry.hpp"

#include "commands.hpp"
#include "doctor.hpp"
#include "graph.hpp"
#include "help.hpp"

#include <cstdio>

namespace go2cpp::cli {
namespace {

const std::vector<CommandSpec>& BuildTable() {
    static const std::vector<CommandSpec> table = {
        {"dump", "从运行中的进程抓取协程 / 调度 / 锁 dump", RunDump, PrintDumpHelp},
        {"status", "读取运行中进程的运行时统计", RunStatus, PrintStatusHelp},
        {"replay", "记录或离线重放一次执行（子命令 record / play）", RunReplay, PrintReplayHelp},
        {"migrate", "导出或恢复可迁移协程（子命令 dump / restore）", RunMigrate, PrintMigrateHelp},
        {"debug", "离线分析 dump / trace / 二进制记录（统计与时间线）", RunDebug, PrintDebugHelp},
        {"doctor", "在线诊断 + 受控唤醒（G2CD/1 帧，单线程命令平面）", RunDoctor, PrintDoctorHelp},
        {"graph", "并发结构状态图（wait-for/resource/fiber-state/gmp/sequence）", RunGraph,
         PrintGraphHelp},
        {"completion", "生成 shell 补全脚本（bash / zsh），命令列表来自本表", RunCompletion,
         PrintCompletionHelp},
    };
    return table;
}

}  // namespace

const std::vector<CommandSpec>& Commands() { return BuildTable(); }

const CommandSpec* FindCommand(std::string_view name) {
    for (const CommandSpec& spec : BuildTable()) {
        if (spec.name == name) {
            return &spec;
        }
    }
    return nullptr;
}

void PrintCommandList() {
    for (const CommandSpec& spec : BuildTable()) {
        const bool needs_space = spec.name.size() >= 10;
        std::printf("  %-10.*s%s%s\n", static_cast<int>(spec.name.size()), spec.name.data(),
                    needs_space ? " " : "", spec.summary.data());
    }
}

}  // namespace go2cpp::cli
