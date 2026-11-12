#include "test_support.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>

void run_error_tests();
void run_control_flow_tests();
void run_context_tests();
void run_channel_tests();
void run_scheduler_tests();
void run_scheduler_stress_tests();
void run_terminal_reclaim_tests();
void run_dynamic_scheduler_tests();
// POSIX-only 测试入口：对应源文件在 Windows 上不编译
// （cmake/Go2CppTests.cmake 的 `if (NOT WIN32) target_sources`）。
// 声明与调用一并排除，否则会出现「未声明就调用」或 LNK2019。
#if !defined(_WIN32)
void run_fiber_tests();
void run_fiber_growable_stack_tests();
#endif
void run_sync_tests();
void run_locks_tests();
void run_future_tests();
#if !defined(_WIN32)
void run_io_tests();
#endif
void run_timer_tests();
void run_beginner_api_tests();
#if !defined(_WIN32)
void run_log_config_tests();
#endif
void run_config_transaction_tests();
#if !defined(_WIN32)
void run_network_tests();
void run_socket_observer_tests();
void run_sse_tests();
// network A2 测试增强（大数据压测 / 固定种子随机 / 三场景 / 混合压力）。
void run_network_a2_tests();
void run_concurrency_a2_tests();
#endif
void run_futex_mutex_tests();
void run_parking_condition_tests();
void run_thread_policy_tests();
void run_fiber_local_tests();
void run_event_go_tests();
void run_fd_manager_tests();
void run_errors_namespace_tests();
void run_strings_tests();
void run_strconv_tests();
void run_fmt_tests();
void run_streams_tests();
void run_time_tests();
// tools A2（压测/随机/场景/混合），单文件见 tests/tools/test_tools_a2.cpp。
void run_tools_a2_tests();
// tools A2 的 fmt 已知差异（修完 fmt 后应全绿）。
void run_tools_a2_known_tests();
void run_hook_tests();
void run_debug_fiber_tests();
void run_debug_scheduler_tests();
#if !defined(_WIN32)
void run_debug_cli_tests();
#endif
void run_debug_sync_tests();
void run_debug_lock_selector_tests();
void run_debug_events_tests();
void run_debug_breakpoints_tests();
void run_debug_signal_dump_tests();
#if !defined(_WIN32)
void run_debug_dump_tests();
void run_debug_a2_tests();
#endif
void run_debug_config_tests();
#if !defined(_WIN32)
void run_resource_replay_tests();
void run_resources_v5_tests();
void run_timer_debug_tests();
void run_timer_replay_tests();
#endif
#if defined(GO2CPP_DIAGNOSTIC) && GO2CPP_DIAGNOSTIC
void run_diagnostic_tests();
#endif
#if !defined(_WIN32)
void run_spin_mutex_tests();
void run_spin_mutex_child(const char* scenario);
#endif

/**
 * @brief 统一运行默认测试集并根据过滤器选择测试模块。
 * @return 所有选定测试通过返回 0，否则返回非零值。
 */
int main() {
    // SpinMutex 的 debug abort 场景由父进程 fork + exec 本程序运行。
    // 必须在 filter 之前分派，否则子进程会重复运行父进程的模块。
    if (const char* child_scenario = std::getenv("GO2CPP_SPIN_MUTEX_CHILD")) {
    #if !defined(_WIN32)
        run_spin_mutex_child(child_scenario);
    #endif
        return 3;
    }
    const char* const filter_value = std::getenv("GO2CPP_TEST_FILTER");
    const std::string_view filter = filter_value ? filter_value : "";
    // 记录过滤器是否真的命中过某个模块。未知名字会让下面每个 selected() 都返回
    // false，于是不执行任何模块却仍然打印 "all checks passed" 并返回 0，把「空跑」
    // 伪装成「通过」（台账 T-08）。这里显式检测并返回非零。
    bool any_selected = false;
    // `concurrency` 是聚合模块名：一次跑完 tests/concurrency/ 下全部已
    // 注册模块。此前它不在合法列表里，多个 agent 用
    // GO2CPP_TEST_FILTER=concurrency 时命中「未匹配任何测试模块」而空跑
    // （台账 T-08）。第二个参数标记该模块是否属于 concurrency 目录，
    // 非 concurrency 模块不受聚合影响。
    const bool concurrency_all = filter == "concurrency";
    const auto selected = [filter, concurrency_all, &any_selected](
                              std::string_view name,
                              bool in_concurrency = false) {
        const bool match = filter.empty() || filter == name ||
                           (concurrency_all && in_concurrency);
        if (match && !filter.empty()) {
            any_selected = true;
        }
        return match;
    };
    if (selected("error")) run_error_tests();
    if (selected("control_flow") || selected("defer")) run_control_flow_tests();
    if (selected("context", true)) run_context_tests();
    if (selected("channel", true)) run_channel_tests();
    if (selected("scheduler", true)) run_scheduler_tests();
    if (selected("scheduler_stress", true)) run_scheduler_stress_tests();
    if (selected("terminal_reclaim", true)) run_terminal_reclaim_tests();
    if (selected("dynamic", true)) run_dynamic_scheduler_tests();
    #if !defined(_WIN32)
    if (selected("fiber", true)) run_fiber_tests();
    if (selected("fiber_growable", true)) run_fiber_growable_stack_tests();
    #endif
    if (selected("sync", true)) run_sync_tests();
    if (selected("locks", true)) run_locks_tests();
    if (selected("future", true)) run_future_tests();
    #if !defined(_WIN32)
    if (selected("io")) run_io_tests();
    #endif
    if (selected("timer", true)) run_timer_tests();
    if (selected("beginner", true)) run_beginner_api_tests();
    #if !defined(_WIN32)
    if (selected("log")) run_log_config_tests();
    #endif
    if (selected("config_transaction")) run_config_transaction_tests();
    #if !defined(_WIN32)
    if (selected("network")) run_network_tests();
    if (selected("network_a2")) run_network_a2_tests();
    if (selected("concurrency_a2", true)) run_concurrency_a2_tests();
    if (selected("socket_observer")) run_socket_observer_tests();
    if (selected("sse")) run_sse_tests();
    #endif
    if (selected("futex_mutex", true)) run_futex_mutex_tests();
    if (selected("parking_condition", true)) run_parking_condition_tests();
    if (selected("thread_policy", true)) run_thread_policy_tests();
    if (selected("fiber_local", true)) run_fiber_local_tests();
    if (selected("event_go", true)) run_event_go_tests();
    if (selected("fd_manager")) run_fd_manager_tests();
    if (selected("errors_ns")) run_errors_namespace_tests();
    if (selected("strings")) run_strings_tests();
    if (selected("strconv")) run_strconv_tests();
    if (selected("fmt")) run_fmt_tests();
    if (selected("streams")) run_streams_tests();
    if (selected("time")) run_time_tests();
    if (selected("tools_a2")) run_tools_a2_tests();
    if (selected("tools_a2_known")) run_tools_a2_known_tests();
    if (selected("debug_fiber")) run_debug_fiber_tests();
    if (selected("debug_scheduler")) run_debug_scheduler_tests();
    #if !defined(_WIN32)
    if (selected("debug_cli")) run_debug_cli_tests();
    #endif
    if (selected("debug_sync")) run_debug_sync_tests();
    if (selected("debug_lock_selector")) run_debug_lock_selector_tests();
    if (selected("debug_events")) run_debug_events_tests();
    if (selected("debug_breakpoints")) run_debug_breakpoints_tests();
    if (selected("debug_signal_dump")) run_debug_signal_dump_tests();
    #if !defined(_WIN32)
    if (selected("debug_dump")) run_debug_dump_tests();
    if (selected("debug_a2")) run_debug_a2_tests();
    #endif
    if (selected("debug_config")) run_debug_config_tests();
    #if !defined(_WIN32)
    if (selected("resource_replay")) run_resource_replay_tests();
    if (selected("resources_v5")) run_resources_v5_tests();
    if (selected("timer_debug")) run_timer_debug_tests();
    if (selected("timer_replay")) run_timer_replay_tests();
    #endif
#if defined(GO2CPP_DIAGNOSTIC) && GO2CPP_DIAGNOSTIC
    if (selected("diagnostic")) run_diagnostic_tests();
#endif
    #if !defined(_WIN32)
    if (selected("spin_mutex", true)) run_spin_mutex_tests();
    #endif
#ifdef GO2CPP_TEST_HOOK
    if (selected("hook")) run_hook_tests();
#endif
    const int failures = go2cpp_tests::g_failures.load(std::memory_order_relaxed);
    if (failures != 0) {
        std::cerr << "[test] failures=" << failures << '\n';
        return 1;
    }
    if (!filter.empty() && !any_selected) {
        // 返回 2 以便与「有用例失败」的 1 区分；调用方与 CI 都能据此发现
        // 过滤器拼错，而不是把 0 个用例当成全部通过。
        std::cerr << "[test] GO2CPP_TEST_FILTER=\"" << filter
                  << "\" 未匹配任何测试模块；本次没有执行任何用例\n";
        return 2;
    }
    std::cout << "[test] all checks passed\n";
    return 0;
}